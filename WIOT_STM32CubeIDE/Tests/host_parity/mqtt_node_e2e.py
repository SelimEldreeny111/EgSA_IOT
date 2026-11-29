"""Direct-MQTT node -> server: run mqtt_node_test(.exe) and decode every frame it
published with the server's own modules (topic parsing, AES envelope, protobuf,
validate_message), as the server's MQTT ingestion would.

usage: mqtt_node_e2e.py --server <server dir> --tool <mqtt_node_test exe> --label <text>
"""
import argparse
import subprocess
import sys

sys.dont_write_bytecode = True
ARGS = argparse.ArgumentParser()
ARGS.add_argument("--server", required=True)
ARGS.add_argument("--tool", required=True)
ARGS.add_argument("--label", required=True)
OPT = ARGS.parse_args()
sys.path.insert(0, OPT.server)
import messages_pb2  # noqa: E402
import input_validation  # noqa: E402
import region_topics  # noqa: E402
from mqtt_impl import MqttNodeClient  # noqa: E402

KEY = bytes(range(16))  # *.example AES key
failures = 0


def check(name, ok, detail=""):
    global failures
    print(("PASS " if ok else "FAIL ") + f"[{OPT.label}] " + name + (f"  [{detail}]" if detail else ""))
    if not ok:
        failures += 1


def topic_matches(pattern, topic):
    """MQTT wildcard match of a server subscription against a node topic."""
    p, t = pattern.split("/"), topic.split("/")
    for i, seg in enumerate(p):
        if seg == "#":
            return True
        if i >= len(t) or (seg != "+" and seg != t[i]):
            return False
    return len(p) == len(t)


run = subprocess.run([OPT.tool], capture_output=True, text=True)
for line in run.stdout.splitlines():
    if line.startswith(("PASS", "FAIL")):
        print(line.replace("PASS ", f"PASS [{OPT.label}] ", 1).replace("FAIL ", f"FAIL [{OPT.label}] ", 1))
        if line.startswith("FAIL"):
            failures += 1
check("firmware-side checks completed", run.returncode == 0 and "MQTT NODE SUMMARY" in run.stdout,
      run.stdout.strip().splitlines()[-1] if run.stdout.strip() else run.stderr[-200:])

client = MqttNodeClient("127.0.0.1", 1883, KEY, "harness", list(region_topics.SUBSCRIPTIONS))
frames = [line.split(" ", 2)[1:] for line in run.stdout.splitlines() if line.startswith("FRAME ")]
acks = {}
for topic, hexdata in frames:
    company, region, node, kind = input_validation.parse_topic(topic)
    plain = client.decrypt_frame_meta(bytes.fromhex(hexdata))[0]
    msg = messages_pb2.Status_Message() if kind == "status" else messages_pb2.Telemetry()
    msg.ParseFromString(plain)
    try:
        input_validation.validate_message(msg, node)
        valid, why = True, ""
    except ValueError as error:
        valid, why = False, str(error)
    subscribed = any(topic_matches(p, topic) for p in region_topics.SUBSCRIPTIONS)
    if kind == "status":
        check(f"server accepts Status on {topic}", valid and msg.node_id == node and subscribed,
              why or f"node={msg.node_id} battery={msg.battery_voltage:.2f}")
    else:
        acks[msg.command_ack_request_id] = (msg.command_ack_cmd_id, msg.command_ack_success, valid, why, topic)

for request, cmd_id in ((3001, 1), (3002, 4), (3003, 2)):
    got = acks.get(request)
    check(f"server accepts reply to request {request} (cmd {cmd_id}) on /data with success", got is not None and got[0] == cmd_id and got[1] and got[2],
          "missing" if got is None else (got[3] or f"cmd={got[0]} success={got[1]} topic={got[4]}"))
check("frames decoded", len(frames) >= 4, f"{len(frames)} frames")
print(f"MQTT_NODE_E2E_FAILURES={failures}")
sys.exit(1 if failures else 0)
