"""Differential test: Arduino vs CubeIDE persistent reset counters.

Every scenario is a sequence of simulated boots. Each boot runs counter_boot as
either firmware (the Arduino counters, or the port's generated Watchdog.cpp boot
path with faked RCC/PWR flags) against one emulated-EEPROM image file. The same scenario runs
four ways (all Arduino, all port, and alternating firmwares starting with either
one, which models moving a board between the two builds). After every boot, the
printed counter state and the whole 8 KB image must be identical in all four.
Fixed expectations are checked too, and so is preservation of the other EEPROM
records (Wi-Fi 0..111, Supmea 128..183, valve 212..231).
"""
import os
import random
import struct
import subprocess
import sys
import tempfile

TOOLS = {"arduino": sys.argv[1], "port": sys.argv[2]}
POR, BOR, PIN, SFT, IWDG = 1 << 27, 1 << 25, 1 << 26, 1 << 28, 1 << 29
SIZE = 8192
WDT_ADDR, POWER_ADDR = 192, 232
failures = 0


def check(name, ok, detail=""):
    global failures
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "  " + detail))
    if not ok:
        failures += 1


def record(magic, count):
    head = struct.pack("<IIII", magic, 1, count, (~count) & 0xFFFFFFFF)
    h = 2166136261
    for b in head:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return head + struct.pack("<I", h)


def boot(fw, image, flags, standby=0, *extra):
    out = subprocess.run([TOOLS[fw], image, "%08x" % flags, str(standby)] + list(extra),
                         capture_output=True, text=True, check=True).stdout.strip()
    return dict(kv.split("=") for kv in out.split())


def run(seed, steps, mode):
    fd, path = tempfile.mkstemp(suffix=".img")
    os.write(fd, seed)
    os.close(fd)
    states, images = [], []
    try:
        for i, step in enumerate(steps):
            if mode in ("arduino", "port"):
                fw = mode
            else:
                first = "arduino" if mode == "alt-arduino" else "port"
                fw = first if i % 2 == 0 else ("port" if first == "arduino" else "arduino")
            states.append(boot(fw, path, *step))
            with open(path, "rb") as f:
                images.append(f.read())
    finally:
        os.remove(path)
    return states, images


def scenario(name, seed, steps, expect_last=None, preserve=None):
    results = {m: run(seed, steps, m) for m in ("arduino", "port", "alt-arduino", "alt-port")}
    ref_states, ref_images = results["arduino"]
    for mode in ("port", "alt-arduino", "alt-port"):
        states, images = results[mode]
        check("%s: %s counter state matches Arduino after every boot" % (name, mode),
              states == ref_states, "%s vs %s" % (states, ref_states))
        check("%s: %s EEPROM image byte-identical after every boot" % (name, mode), images == ref_images)
    if expect_last:
        last = ref_states[-1]
        check("%s: final state %s" % (name, expect_last),
              all(last[k] == v for k, v in expect_last.items()), str(last))
    if preserve:
        final = results["port"][1][-1]
        kept = all(final[i] == seed[i] for i in range(SIZE)
                   if not (WDT_ADDR <= i < WDT_ADDR + 20 or POWER_ADDR <= i < POWER_ADDR + 20))
        check("%s: Wi-Fi/Supmea/valve bytes outside the counters preserved" % name, kept)
    return ref_states


blank = b"\xff" * SIZE
# Reset-cause classification: every RCC_CSR flag combination (bits 25..31) with
# and without the Standby flag, one fresh boot each, Arduino vs port boot path.
mismatch = []
for bits in range(128):
    for standby in (0, 1):
        got = {}
        for fw in ("arduino", "port"):
            fd, path = tempfile.mkstemp(suffix=".img")
            os.write(fd, blank)
            os.close(fd)
            try:
                st = boot(fw, path, bits << 25, standby)
            finally:
                os.remove(path)
            got[fw] = (st["WDT"], st["POWER"])
        if got["arduino"] != got["port"]:
            mismatch.append((bits << 25, standby, got))
check("reset-cause classification, 256 flag/standby combinations", not mismatch, str(mismatch[:4]))

boots = [(POR | PIN,), (IWDG | PIN,), (IWDG | PIN,), (PIN,), (SFT | PIN,), (BOR | PIN,),
         (POR | PIN, 1), (IWDG | PIN,)]
scenario("blank flash, mixed resets", blank, boots,
         {"WDT": "3", "POWER": "2", "WDT_OK": "1", "POWER_OK": "1", "WDT_INVALID": "0"})

seeded = bytearray(blank)
seeded[WDT_ADDR:WDT_ADDR + 20] = record(0x57444331, 5)
seeded[POWER_ADDR:POWER_ADDR + 20] = record(0x50574331, 9)
scenario("reference-format records, clears", bytes(seeded),
         [(PIN, 0, "clear-wdt"), (PIN, 0, "clear-wdt"), (POR, 0, "clear-power"), (IWDG,)],
         {"WDT": "1", "POWER": "0", "CLEAR": "-1"})
st = scenario("reference-format records read", bytes(seeded), [(PIN,)])
check("Python-built Arduino record decodes as WDT=5 POWER=9",
      st[0]["WDT"] == "5" and st[0]["POWER"] == "9", str(st[0]))

sat = bytearray(blank)
sat[WDT_ADDR:WDT_ADDR + 20] = record(0x57444331, 0xFFFFFFFE)
sat[POWER_ADDR:POWER_ADDR + 20] = record(0x50574331, 0xFFFFFFFE)
scenario("saturation at UINT32_MAX", bytes(sat), [(IWDG,), (IWDG,), (POR,), (POR,)],
         {"WDT": "4294967295", "POWER": "4294967295"})

bad = bytearray(blank)
bad[WDT_ADDR:WDT_ADDR + 20] = bytes(range(1, 21))
rec = bytearray(record(0x50574331, 3))
rec[19] ^= 0x01
bad[POWER_ADDR:POWER_ADDR + 20] = rec
scenario("corrupt records recover at zero", bytes(bad), [(PIN,), (IWDG,), (PIN,)],
         {"WDT": "1", "POWER": "0", "WDT_INVALID": "0", "POWER_INVALID": "1"})
st = scenario("corrupt records flagged", bytes(bad), [(PIN,)])
check("corrupt records reported invalid", st[0]["WDT_INVALID"] == "1" and st[0]["POWER_INVALID"] == "1", str(st[0]))

zero = bytearray(blank)
zero[WDT_ADDR:WDT_ADDR + 20] = bytes(20)
st = scenario("all-zero record is blank, not invalid", bytes(zero), [(PIN,)], {"WDT_INVALID": "0", "WDT": "0"})

rng = random.Random(20261120)
other = bytearray(rng.getrandbits(8) for _ in range(SIZE))
other[WDT_ADDR:WDT_ADDR + 20] = record(0x57444331, 2)
other[POWER_ADDR:POWER_ADDR + 20] = b"\xff" * 20
scenario("shared sector with other records", bytes(other),
         [(IWDG,), (POR,), (PIN, 0, "clear-wdt"), (POR, 0, "clear-power")],
         {"WDT": "0", "POWER": "0"}, preserve=True)

scenario("flash commit failure keeps RAM count, reports unhealthy", blank, [(IWDG, 0, "fail-flush")],
         {"WDT": "1", "WDT_OK": "0"})
scenario("clear failure keeps RAM count", bytes(seeded), [(PIN, 0, "clear-wdt", "fail-flush")],
         {"WDT": "5", "CLEAR": "0", "WDT_OK": "0"})

print("COUNTER_FAILURES=%d" % failures)
sys.exit(1 if failures else 0)
