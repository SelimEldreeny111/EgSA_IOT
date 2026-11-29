"""End-to-end check: real CubeIDE firmware code (host build) -> real server decode/validation code.

Uses the server's own modules from the project folder (read-only import; no bytecode is written):
  mqtt_impl.MqttNodeClient.decrypt_frame_meta / encrypt_frame_static  (AES-CBC framing)
  messages_pb2 (server schema == Arduino schema)
  input_validation.parse_topic / validate_message
  region_topics.SUBSCRIPTIONS / command_topic
"""
import argparse
import os
import subprocess
import sys

sys.dont_write_bytecode = True
ARGS = argparse.ArgumentParser(description=__doc__)
ARGS.add_argument("--server", required=True, help="server folder containing messages_pb2.py")
ARGS.add_argument("--tool", required=True, help="path to the built b_codec_tool executable")
ARGS.add_argument("--appconfig", required=True, help="AppConfig.cpp used for the CubeIDE build")
OPT = ARGS.parse_args()
SERVER = OPT.server
sys.path.insert(0, SERVER)
import messages_pb2  # noqa: E402
import input_validation  # noqa: E402
import region_topics  # noqa: E402
from mqtt_impl import MqttNodeClient  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
B_TOOL = OPT.tool
KEY = bytes(range(16))  # both firmwares' *.example secrets use 00..0F
RESULTS = []


def check(name, condition, detail=""):
    RESULTS.append((name, bool(condition), detail))
    print(("PASS " if condition else "FAIL ") + name + (f"  [{detail}]" if detail else ""))


def run_b(*args):
    out = subprocess.run([B_TOOL, *args], capture_output=True, text=True)
    kv = {}
    for line in out.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            kv[k] = v
    return kv, out


def topic_matches(pattern, topic):
    p, t = pattern.split("/"), topic.split("/")
    for i, seg in enumerate(p):
        if seg == "#":
            return True
        if i >= len(t):
            return False
        if seg != "+" and seg != t[i]:
            return False
    return len(p) == len(t)


client = MqttNodeClient("127.0.0.1", 1883, KEY, "harness", list(region_topics.SUBSCRIPTIONS))

# ---------------------------------------------------------------- 1. Status at boot
kv, raw = run_b("boot-status", "2048")
NODE = int(kv["NODE_ID"])
PREFIX = kv["PREFIX"]
frame = bytes.fromhex(kv["FRAME"])
plain, dec_len, pad_len, ver, iv, clen = client.decrypt_frame_meta(frame)
check("server decrypts CubeIDE Status envelope", len(plain) > 0, f"frame={len(frame)}B proto={len(plain)}B pad={pad_len}")
st = messages_pb2.Status_Message()
st.ParseFromString(plain)
try:
    input_validation.validate_message(st, NODE)
    check("server validate_message accepts CubeIDE Status", True)
except ValueError as e:
    check("server validate_message accepts CubeIDE Status", False, str(e))
print("  decoded boot Status:", {f.name: getattr(st, f.name) for f in st.DESCRIPTOR.fields if f.number <= 25})
check("boot Status reports zero, invalid flow before the first TUF read (no placeholder values)",
      st.flow_rate == 0 and st.velocity == 0 and st.flow_rate_per_day == 0 and st.flow_rate_per_month == 0
      and st.flow_rate_per_year == 0 and not st.flow_live_valid and not st.flow_period_totals_valid,
      f"flow_rate={st.flow_rate} velocity={st.velocity} day={st.flow_rate_per_day} month={st.flow_rate_per_month} year={st.flow_rate_per_year}")
check("boot Status before first soil read is flagged invalid", st.soil_moisture_temp_valid == 0)
check("Status carries the Arduino v2 fields (power NORMAL/ACTIVE, TUF meter type, valve unknown)",
      st.power_mode == 1 and st.power_state == 1 and st.flow_meter_type == (1 if st.sensor_mask & 1 else 0)
      and st.node_status == 2 and not st.HasField("secondary_flow_meter"),
      f"power_mode={st.power_mode} power_state={st.power_state} flow_meter_type={st.flow_meter_type} node_status={st.node_status}")
check("untrusted boot RTC is not presented as a valid sample time", not st.sample_time_valid)

# ---------------------------------------------------------------- 2. Status after an HNDA read
kv, _ = run_b("status-after-hnda")
plain = client.decrypt_frame_meta(bytes.fromhex(kv["FRAME"]))[0]
st = messages_pb2.Status_Message()
st.ParseFromString(plain)
check("HNDA reading survives node->server path", abs(st.soil_temperature - 23.4) < 1e-4 and abs(st.soil_moisture - 41.5) < 1e-4 and st.soil_moisture_temp_valid == 1,
      f"T={st.soil_temperature} M={st.soil_moisture} valid={st.soil_moisture_temp_valid} mask={st.sensor_mask}")

# ---------------------------------------------------------------- 3. Telemetry (GOSTM without request_id)
kv, _ = run_b("telemetry")
plain = client.decrypt_frame_meta(bytes.fromhex(kv["FRAME"]))[0]
tl = messages_pb2.Telemetry()
tl.ParseFromString(plain)
try:
    input_validation.validate_message(tl, NODE)
    check("server validate_message accepts CubeIDE Telemetry", True, f"sampling_rate={tl.sampling_rate} Transmission_rate={tl.Transmission_rate}")
except ValueError as e:
    check("server validate_message accepts CubeIDE Telemetry", False, str(e))
check("GOSTM without request_id carries no ACK correlation (as on the Arduino)",
      tl.command_ack_request_id == 0 and tl.command_ack_cmd_id == 0 and not tl.command_ack_success)

# ---------------------------------------------------------------- 4. Server-built commands -> CubeIDE node
def server_cmd(node, cmd_id, data, request_id):
    m = messages_pb2.CMD_Message(node_id=node, cmd_id=cmd_id, cmd_data=data, request_id=request_id)
    return MqttNodeClient.encrypt_frame_static(m.SerializeToString(), KEY)["payload"]

for (name, cid, data, rid, expect) in [
    ("SRATE 60s", 1, 60, 1001, ("AFTER_SRATE_MS", "60000")),
    ("STRAN 86400s", 2, 86400, 1002, ("AFTER_STRAN_MS", "86400000")),
    ("STRAN 86401s (Arduino rejects >86400)", 2, 86401, 1003, ("AFTER_STRAN_MS", "15000")),
    ("SRATE 100000s (Arduino rejects >86400)", 1, 100000, 1004, ("AFTER_SRATE_MS", "10000")),
    ("STIME 1763550000 (valid)", 3, 1763550000, 1005, ("AFTER_EPOCH", "1763550000")),
    ("STIME 0 (Arduino rejects < 2024-01-01)", 3, 0, 1006, ("AFTER_EPOCH", "1704067200")),
    ("STIME 946684799 (1999)", 3, 946684799, 1007, ("AFTER_EPOCH", "1704067200")),
]:
    frame = server_cmd(NODE, cid, data, rid)
    kv, _ = run_b("decode-cmd", frame.hex())
    ok_decode = kv.get("DECODE_OK") == "1" and kv.get("CMD_ID") == str(cid) and kv.get("CMD_DATA") == str(data)
    check(f"CubeIDE decodes server command {name} (request_id={rid})", ok_decode,
          f"node={kv.get('NODE_ID')} cmd={kv.get('CMD_ID')} data={kv.get('CMD_DATA')}")
    key, want = expect
    check(f"  effect of {name} matches Arduino-expected state", kv.get(key) == want, f"{key}={kv.get(key)} expected={want}")

# ---------------------------------------------------------------- 5. Command ACK replies, as the server's command journal sees them
for (name, cid, data, rid, want_success, want_flash) in [
    ("SRATE 60s", 1, 60, 2001, True, False),
    ("STRAN 86401s (out of range)", 2, 86401, 2002, False, False),
    ("STIME valid", 3, 1763550000, 2003, True, False),
    ("VALVE open (commissioned TB6612FNG defaults, as the Arduino)", 5, 1, 2004, True, False),
    ("FLASH_STATUS (journal enabled, no chip fitted)", 10, 0, 2005, True, True),
    ("GOSTM with request_id", 4, 0, 2006, True, False),
    ("FLASH_LAST (no chip fitted: nothing retained)", 11, 0, 2007, False, True),
]:
    kv, _ = run_b("reply-cmd", server_cmd(NODE, cid, data, rid).hex())
    if kv.get("REPLY_OK") != "1":
        check(f"ACK reply for {name}", False, "no reply frame")
        continue
    tl = messages_pb2.Telemetry()
    tl.ParseFromString(client.decrypt_frame_meta(bytes.fromhex(kv["FRAME"]))[0])
    try:
        input_validation.validate_message(tl, NODE)
        valid, why = True, ""
    except ValueError as e:
        valid, why = False, str(e)
    ok = (valid and tl.command_ack_request_id == rid and tl.command_ack_cmd_id == cid
          and tl.command_ack_success == want_success and tl.HasField("flash_log") == want_flash
          # Arduino with APP_ENABLE_SPI_FLASH and no S25FL064L answering: state 1 = Missing.
          and (not want_flash or tl.flash_log.state == 1))
    check(f"ACK reply for {name}: request_id echoed, success={want_success}", ok,
          why or f"request={tl.command_ack_request_id} cmd={tl.command_ack_cmd_id} success={tl.command_ack_success} flash_log={tl.HasField('flash_log')}")

# ---------------------------------------------------------------- 6. Topic contract
for suffix in ("status", "data"):
    topic = f"{PREFIX}/{NODE}/{suffix}"  # GatewayApp.cpp buildNodeTopic("%s/%u/%s")
    subscribed = any(topic_matches(p, topic) for p in region_topics.SUBSCRIPTIONS)
    try:
        input_validation.parse_topic(topic)
        parsed, why = True, ""
    except ValueError as e:
        parsed, why = False, str(e)
    check(f"server receives CubeIDE gateway uplink topic '{topic}'", subscribed and parsed,
          "not matched by server subscriptions " + str(region_topics.SUBSCRIPTIONS) if not subscribed else why)

# ---------------------------------------------------------------- 7. Failed TUF read as the server classifies it
import flow_schema  # noqa: E402
kv, _ = run_b("status-failed-tuf")
st = messages_pb2.Status_Message()
st.ParseFromString(client.decrypt_frame_meta(bytes.fromhex(kv["FRAME"]))[0])
meta = flow_schema.extract_flow_metadata(st)
check("server does not treat a failed TUF read as valid flow",
      not meta["flow_live_valid"] and not meta["flow_period_totals_valid"],
      f"flow_live_valid={meta['flow_live_valid']} flow_period_totals_valid={meta['flow_period_totals_valid']} (flow_schema.py)")

passed = sum(1 for _, ok, _ in RESULTS if ok)
print(f"\nSUMMARY: {passed}/{len(RESULTS)} checks passed")
sys.exit(0 if passed == len(RESULTS) else 1)
