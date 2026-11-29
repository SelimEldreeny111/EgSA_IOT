"""Differential test: Arduino vs CubeIDE Supmea meter + RTC calendar consumption.

usage: supmea_parity.py <variant>=<ref.exe>,<port.exe> [...]

For every build variant (calendar zone, jump limit, checkpoint period, reset flag)
the same scripted SUP-FMC240 Modbus replies are fed to the unmodified Arduino
sources and to the port. Each scenario is a sequence of boots. A boot is one
process run: it restores the persisted state (RTC backup DR0..DR13 plus the
8 KB EEPROM image), samples, and saves the state again. Every scenario runs four
ways: all Arduino, all port, and alternating firmware starting with either one
(a board re-flashed between the two builds). All printed metrics (floats
compared bit-exactly), the Modbus request and delay counts, and the persisted
state after every boot must be identical.
"""
import math
import os
import random
import re
import struct
import subprocess
import sys
import tempfile

failures = 0


def check(name, ok, detail=""):
    global failures
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "  " + detail))
    if not ok:
        failures += 1


def words(value):
    hi, lo = struct.unpack(">HH", struct.pack(">f", value))
    return [hi, lo]


def sample(epoch, fwd, rev=0.0, net=None, flow=1.5, vel=0.8, ratio=12.5, epd=0, unit=3,
           epd_alarm=0, exc_alarm=0, trusted=1, tcode=0, lcode=0):
    net = fwd - rev if net is None else net
    totals = words(fwd) + words(rev) + words(net)
    live = words(flow) + words(vel) + words(ratio) + [epd, unit, epd_alarm, exc_alarm]
    return "S %d %d %d %s %d %s" % (epoch, trusted, tcode, " ".join("%x" % w for w in totals),
                                    lcode, " ".join("%x" % w for w in live))


def wipe_backup(state):
    return bytes(56) + state[56:]


def run_boot(exe, state_path, lines):
    fd, script = tempfile.mkstemp(suffix=".txt")
    os.write(fd, ("\n".join(lines) + "\n").encode())
    os.close(fd)
    try:
        out = subprocess.run([exe, state_path, script], capture_output=True, text=True, timeout=120)
        if out.returncode != 0:
            return ["EXIT %d %s" % (out.returncode, out.stderr.strip()[:200])]
        return out.stdout.strip().splitlines()
    finally:
        os.remove(script)


def run(boots, exes, mode):
    fd, state_path = tempfile.mkstemp(suffix=".state")
    os.close(fd)
    os.remove(state_path)  # first boot starts from erased flash and empty backup registers
    outputs, states = [], []
    try:
        for i, (transform, lines) in enumerate(boots):
            if transform and os.path.exists(state_path):
                with open(state_path, "rb") as f:
                    data = transform(f.read())
                with open(state_path, "wb") as f:
                    f.write(data)
            if mode in ("arduino", "port"):
                fw = mode
            else:
                first, second = ("arduino", "port") if mode == "alt-arduino" else ("port", "arduino")
                fw = first if i % 2 == 0 else second
            outputs.append(run_boot(exes[fw], state_path, lines))
            with open(state_path, "rb") as f:
                states.append(f.read())
    finally:
        if os.path.exists(state_path):
            os.remove(state_path)
    return outputs, states


def scenario(variant, name, boots, exes, expect=None):
    results = {m: run(boots, exes, m) for m in ("arduino", "port", "alt-arduino", "alt-port")}
    ref_out, ref_states = results["arduino"]
    samples = sum(len(o) for o in ref_out)
    bad_exit = [l for o in ref_out for l in o if l.startswith("EXIT")]
    check("[%s] %s: reference ran (%d samples, %d boots)" % (variant, name, samples, len(boots)),
          not bad_exit and samples == sum(len(b[1]) for b in boots), str(bad_exit[:1]))
    for mode in ("port", "alt-arduino", "alt-port"):
        out, states = results[mode]
        diff = next(((b, i, r, o) for b, (ro, oo) in enumerate(zip(ref_out, out))
                     for i, (r, o) in enumerate(zip(ro, oo)) if r != o), None)
        same_len = all(len(a) == len(b) for a, b in zip(ref_out, out))
        check("[%s] %s: %s metrics identical to Arduino" % (variant, name, mode),
              diff is None and same_len,
              "" if diff is None else "boot %d sample %d\n      arduino: %s\n      %s: %s" % (diff[0], diff[1], diff[2], mode, diff[3]))
        bad = [i for i, (a, b) in enumerate(zip(ref_states, states)) if a != b]
        check("[%s] %s: %s persisted backup+EEPROM state identical after every boot" % (variant, name, mode),
              not bad, "first differing boot %s" % (bad[:1],))
    if expect:
        expect(variant, name, ref_out, ref_states)
    return ref_out


def field(line, key):
    for part in line.split():
        if part.startswith(key + "="):
            return part.split("=", 1)[1]
    raise KeyError(key)


def hexfloat(line, key):
    return struct.unpack(">f", bytes.fromhex(field(line, key)))[0]


T0 = 1735675200  # 2024-12-31 20:00:00 UTC


# Volumetric unit codes 0..5 (L/h, L/min, L/s, m3/h, m3/min, m3/s) -> m3/h factor.
FLOW_FACTORS = [1 / 1000, 60 / 1000, 3600 / 1000, 1, 60, 3600]


def flow_ok(line, meter_value, unit):
    """Live flow as both firmwares report it for the configured unit code."""
    if unit >= 6:  # mass units: live data rejected
        return field(line, "live") == "0" and hexfloat(line, "flow") == 0.0
    want = meter_value * FLOW_FACTORS[unit]
    return field(line, "live") == "1" and abs(hexfloat(line, "flow") - want) <= 1e-5 * max(1.0, want)


def scenarios(variant, exes, cfg):
    # 1. Steady flow across midnight, month and year; backup restore; flash fallback.
    boot1 = [sample(T0 + i * 600, 12345.5 + 0.25 * i) for i in range(60)]
    boot2 = [sample(T0 + 36000 + i * 600, 12345.5 + 0.25 * (60 + i)) for i in range(12)]
    boot3 = [sample(T0 + 50000 + i * 900, 12345.5 + 0.25 * (72 + i)) for i in range(12)]

    def expect_steady(v, n, out, states):
        last = out[0][-1]
        if cfg["reset"]:
            return
        check("[%s] %s: totals advance after the baseline (period valid, meter flow 1.5 in unit %d)" % (v, n, cfg["unit"]),
              field(last, "period") == "1" and hexfloat(last, "year") > 0.0 and flow_ok(last, 1.5, cfg["unit"]),
              last[:160])
    scenario(variant, "steady flow across midnight/month/year, backup restore, flash fallback",
             [(None, boot1), (None, boot2), (wipe_backup, boot3)], exes, expect_steady)

    # 2. Cairo DST transitions (2025-04-25 start, 2025-10-30 end), 5-minute samples.
    april = 1745532000 - 6 * 3600   # 2025-04-24 22:00 UTC is the start; begin 6 h earlier
    october = 1761858000 - 6 * 3600  # 2025-10-30 21:00 UTC is the end
    scenario(variant, "Cairo DST start/end windows",
             [(None, [sample(april + i * 300, 500.0 + 0.01 * i) for i in range(150)]),
              (None, [sample(october + i * 300, 900.0 + 0.01 * i) for i in range(150)])], exes)

    # 3. Clock and counter edge cases.
    e = 1740000000
    edge = [sample(e, 100.0, trusted=0),              # untrusted RTC
            sample(e + 60, 100.0),                     # baseline
            sample(e + 120, 100.5),
            sample(e + 180, 100.499),                  # 1 L backwards: noise, kept high-water mark
            sample(e + 240, 50.0),                     # counter reset
            sample(e + 300, 50.2),
            sample(e + 200, 50.3),                     # RTC moved backward
            sample(e + 400, 50.4),
            sample(e + 400, 50.4),                     # repeated second
            sample(e + 460, 5000.0),                   # 4950 m3 in 60 s: anomaly when a limit is set
            sample(e + 520, 5000.1),
            sample(1700000000, 5000.2),                # before 2024: never trusted
            sample(e + 90000, 5001.0),                 # next day
            sample(e + 3 * 86400, 5003.0)]             # gap of two days
    def expect_edge(v, n, out, states):
        o = out[0]
        if cfg["reset"]:
            return
        ok = (field(o[0], "quality") == "6" and field(o[0], "period") == "0" and field(o[0], "rtc") == "0"
              and field(o[1], "quality") == "2" and field(o[2], "period") == "1"
              and field(o[4], "quality") == "4" and field(o[6], "period") == "0"
              and field(o[11], "rtc") == "0" and field(o[11], "quality") == "6")
        check("[%s] %s: TimeUncertain/Partial/CounterReset/backward-clock classification" % (v, n), ok,
              " | ".join("q=%s p=%s" % (field(l, "quality"), field(l, "period")) for l in o))
        jump = field(o[9], "quality")
        want = "5" if cfg["maxflow"] else "2"  # 2: still PARTIAL after the backward clock
        check("[%s] %s: 4950 m3 in 60 s is %s" % (v, n, "an anomaly" if cfg["maxflow"] else "accepted (limit disabled)"),
              jump == want, "quality=" + jump)
    scenario(variant, "untrusted RTC, noise, counter reset, backward clock, jump, gaps", [(None, edge)], exes,
             expect_edge)

    # 4. Modbus and value failures, units and alarms.
    f = 1750000000
    fail = [sample(f, 10.0),
            sample(f + 60, 10.1, tcode=1),              # totals timeout (retried)
            sample(f + 120, 10.2, tcode=2),             # totals CRC error (retried)
            sample(f + 180, 10.3, tcode=3),             # Modbus exception (not retried)
            sample(f + 240, 10.4, lcode=1),             # live timeout
            sample(f + 300, 10.5, lcode=3),
            sample(f + 360, 10.6, flow=float("nan")),   # live NaN
            sample(f + 420, 10.7, unit=6),              # kg/h: mass unit, live rejected
            sample(f + 480, 10.8, unit=12),             # out of range unit code
            sample(f + 540, -1.0),                      # negative forward total
            sample(f + 600, 10.9, net=float("nan")),
            sample(f + 660, float("inf")),
            sample(f + 720, 11.0, rev=2.5, net=-3.25),
            sample(f + 780, 11.1, epd_alarm=1, exc_alarm=1, epd=80),
            sample(f + 840, 11.2, tcode=1, lcode=1),
            sample(f + 900, 3.0e9),                     # very large totalizer (liters > 2^32)
            sample(f + 960, 3.0e9 + 1024.0)]
    fail += [sample(f + 1000 + 60 * u, 11.3 + 0.01 * u, flow=123.456, unit=u) for u in range(12)]
    def expect_fail(v, n, out, states):
        o = out[0]
        reqs = [field(l, "requests") for l in o[:6]]
        check("[%s] %s: retries: transport errors twice, exceptions once (requests %s)" % (v, n, reqs),
              reqs == ["2", "3", "3", "2", "3", "2"])
        check("[%s] %s: 100 ms before every Modbus attempt" % (v, n),
              all(int(field(l, "delay")) == 100 * int(field(l, "requests")) for l in o), "")
        # Since 22 Nov (Arduino): the unit is APP_SUPMEA_FLOW_UNIT_CODE, the meter's
        # unit register is no longer read, and the 4-register live block has no alarms.
        units = o[17:29]
        check("[%s] %s: configured unit %d applied to every reading, meter unit register ignored" % (v, n, cfg["unit"]),
              all(flow_ok(units[u], 123.456, cfg["unit"]) for u in range(12)))
        check("[%s] %s: alarm flags not reported (4-register live read)" % (v, n), field(o[13], "alarm") == "0")
        check("[%s] %s: negative / infinite totals invalidate cumulative totals" % (v, n),
              field(o[9], "cumulative") == "0" and field(o[11], "cumulative") == "0")
        check("[%s] %s: net total may be negative (-3250 L)" % (v, n), field(o[12], "net") == "-3250")
        check("[%s] %s: 3e9 m3 totalizer kept as 64-bit liters" % (v, n), field(o[15], "fwd") == "3000000000000")
    scenario(variant, "Modbus failures, invalid floats, units 0-11, alarms, large totals", [(None, fail)], exes,
             expect_fail)

    # 5. Seeded random walk over several boots, including backup loss.
    rng = random.Random(hash(variant) & 0xFFFF)
    boots, epoch, total = [], 1704070000 + rng.randrange(0, 40000000), 1000.0
    for b in range(4):
        lines = []
        for _ in range(45):
            r = rng.random()
            epoch += rng.choice([1, 30, 600, 3600, 7200, 40000, 86400, 200000])
            if r < 0.05:
                epoch -= rng.randrange(1, 5000)
            total += rng.choice([0.0, 0.001, 0.25, 3.0, 40.0]) if rng.random() > 0.03 else -rng.choice([0.001, 200.0])
            lines.append(sample(epoch, max(total, 0.0), trusted=0 if rng.random() < 0.05 else 1,
                                tcode=rng.choice([0] * 18 + [1, 3]), lcode=rng.choice([0] * 18 + [1, 2]),
                                unit=rng.choice([3, 3, 3, 0, 1, 2, 4, 5, 7]), flow=rng.uniform(0, 50)))
        boots.append((wipe_backup if b == 2 else None, lines))
    scenario(variant, "seeded random walk, 4 boots, backup loss at boot 3", boots, exes)


def main():
    pairs = []
    for arg in sys.argv[1:]:
        name, exes = arg.split("=", 1)
        ref, port = exes.split(",")
        pairs.append((name, {"arduino": ref, "port": port}))
    for name, exes in pairs:
        cal = {fw: subprocess.run([exe, "calendar"], capture_output=True, text=True).stdout.strip()
               for fw, exe in exes.items()}
        check("[%s] calendar keys identical over 1.37M epochs 2024-2099 (incl. Cairo DST windows): %s"
              % (name, cal["arduino"]), cal["arduino"] == cal["port"] and "failures=0" in cal["arduino"],
              "port: " + cal["port"])
        unit = re.search(r"unit(\d+)", name)
        scenarios(name, exes, {"reset": "reset" in name, "maxflow": "maxflow" in name,
                               "unit": int(unit.group(1)) if unit else 3})
    print("SUPMEA_FAILURES=%d" % failures)
    sys.exit(1 if failures else 0)


main()
