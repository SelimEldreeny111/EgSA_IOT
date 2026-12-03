# WIOT LoRa routing: bench test plan

Revision 1, 30 November 2026. This plan covers the first hardware run of the routed Arduino firmware and the v1.31 server in the Routing Project (`IOT/Routing Project`, branch `routing`). Until now everything was checked on the host only: unit tests, the network simulator (64 scenario checks under 300 seeds) and the scale report. The CubeIDE firmware has no routing yet and is not part of this plan.

The design is in [WIOT_ROUTING_DESIGN.md](WIOT_ROUTING_DESIGN.md). Section numbers in brackets, such as (5.6), point to it. Flow scenario numbers (FS1–FS10) are the ten seniors' scenarios of design section 11.

## 0. Read this first

1. **Every radio module must be set to 4.8 kbps.** The firmware does not write or read the AS32 settings (`AS32_AUTO_APPLY_CONFIG` is 0). The `air_bps=4800` that `route_start` prints is the compiled value, not the module's. A module left at 2.4 kbps hears nothing from the others and fails silently. Step B0.3 sets and checks every module.
2. **Set the clock (STIME) before any sleep test.** A node with an untrusted RTC refuses to sleep and logs `Power: sleep rejected because RTC time is invalid`.
3. **Report periods of minutes, not seconds.** The bench default transmission period is 15 s, which a routed network cannot carry (6.2). Use 60 s on the bench (the D13 bench demo), 300 s or more in the soak.
4. **Unique addresses.** Node IDs and gateway IDs share one address space, 1–1022. Two devices with the same address corrupt each other's routes.
5. **Flash every device with the reboot-jump fix (30 Nov 2026).** After a cold reboot a node's sequence number now jumps 101–200 ahead, which the server counts as a reboot jump. Older routed builds jumped only 1–100, and the server counted that as up to 99 lost messages per reboot (design section 4). B7.4 checks it.
6. **1 W modules.** The AS32-TTL-1W-C draws several hundred mA while sending at full power. Size the supplies for it. Never power a module without an antenna or a 50 Ω load.

## 1. Bench network

| Label | Role | Address | Build | Power | Notes |
|---|---|---:|---|---|---|
| G1 | Gateway | 1 | ESP8266 Wi-Fi, `APP_ENABLE_SPI_FLASH=true`, S25FL064L fitted | NORMAL | flash outbox (B8) |
| G2 | Gateway | 2 | SIM800 or a second ESP8266 | NORMAL | failover (B5) |
| R1 | Router (sensor node) | 21 | node, `APP_LORA_ROUTER=1` or console option 24 | NORMAL (required) | |
| R2 | Router (sensor node) | 22 | as R1 | NORMAL (required) | alternate parent |
| S1 | Sensor | 11 | node | NORMAL | |
| S2 | Sensor | 12 | node | NORMAL | |
| S3 | Sensor, sleeping | 13 | node | controller and LoRa POWER_DOWN (RTC_PERIODIC) | B6 |
| L1, LG | Legacy node and gateway | 31, – | `APP_LORA_ROUTING=0` | NORMAL | optional, B12 |

The minimum for the first runs (B1–B4) is G1, R1, S1 and S2: the D13 bench demo of 1 gateway, 1 router and 2–3 nodes over 2 hops.

```text
     MQTT broker ─── Server v1.31 (Routing tab)
        │      \
      G1 (1)   G2 (2)          gateways
        │   \   /  │
      R1 (21) R2 (22)          routers, always listening
      /   \      \
  S1 (11) S2 (12) S3 (13)      sensors; S3 sleeps between reports
```

### 1.1 Getting more than one hop on a bench

1 W modules on one table all hear each other. A sensor then picks the gateway as its parent, because the gateway's rank 0 always wins, and no router is used. Ways to force the tree:

* **Bench neighbour filter (recommended for B2–B7):** build every board with `APP_ROUTING_BENCH_TOOLS 1` and set on each board, from its debug console, which neighbours it must not hear (section 2.1). The routing engine then behaves as if those neighbours were out of range, and the topology can be changed without moving boards or reflashing. Set a cut on **both** ends: for G1 – R1 – S1, type `ignore 11` on G1 and `ignore 1` on S1. A cut on one end only is an asymmetric link (useful in B5.1).
* **Distance:** put the sensors in another room or on another floor than the gateway, with the router between. This is the most realistic method; use it at least for B1.4 and once for B3 to confirm the filter results.
* **TX power:** set the sensors and the gateway to LOW (OPTION byte `0x43` instead of `0x40`, B0.3) and add distance.
* **Shielding:** put a sensor in a metal box, or fit a 50 Ω termination instead of its antenna, so that only the nearest router hears it.

The filter works above the radio: a filtered board still receives the bytes, so listen-before-talk still waits for them and frames can still collide as on one table. Collisions are therefore a little worse than with real distance, never better.

Check the result on the Routing tab before each multi-hop test: S1 must show parent R1 and 2 hops.

Filter settings for the bench network of section 1 (each line is typed on the board named first):

| Topology | G1 | G2 | R1 | R2 | S1 | S2 | S3 |
|---|---|---|---|---|---|---|---|
| B2: everyone in range | `ignore none` | `ignore none` | `ignore none` | `ignore none` | `ignore none` | `ignore none` | `ignore none` |
| B3.1/B3.2: sensors behind R1 | `ignore 11 12 13` | `ignore 11 12 13` | `ignore none` | `ignore 11 12 13` | `ignore 1 2 22` | `ignore 1 2 22` | `ignore 1 2 22` |
| B3.3: chain G1 – R2 – R1 – sensors | `ignore 21 11 12 13` | `ignore 21 22 11 12 13` | `ignore 1 2` | `ignore 2 11 12 13` | `ignore 1 2 22` | `ignore 1 2 22` | `ignore 1 2 22` |
| B5.2/B6.4: sensors hear R1 and R2 | `ignore 11 12 13` | `ignore 11 12 13` | `ignore none` | `ignore none` | `ignore 1 2` | `ignore 1 2` | `ignore 1 2` |
| B5.4: R1 hears G1 and G2, sensors behind R1 | `ignore 11 12 13` | `ignore 11 12 13` | `ignore none` | powered off | `ignore 1 2 22` | `ignore 1 2 22` | `ignore 1 2 22` |

Every cut in this table is set on both ends (if A ignores B, B ignores A).

Before a site build, **set `APP_ROUTING_BENCH_TOOLS` back to 0**: a saved list in EEPROM would silently cut links (a build without the option never reads it).

## 2. Equipment

* 7 WIOT node boards (STM32F401) with AS32-TTL-1W-C modules and 433 MHz antennas, plus 2 for B12. Optional 50 Ω terminations or attenuators.
* RS485 sensors or the sensor simulators, so the nodes have readings to send.
* One USB-UART adapter per board for the debug console (PA2/PA3, 115200 8N1). All consoles are captured on **one PC** with `tools/routing_bench/bench_log.py` (section 2.1), which stamps every line with the same clock. Latencies are measured between consoles, so all lines need the same clock.
* A logic analyser with at least 6 channels (B1).
* A current meter or power analyser for the sleeping node (B6.6).
* An S25FL064L on G1's SPI1 (PA4–PA7).
* A Wi-Fi access point that can be switched off (B8), a bench MQTT broker, and an MQTT client to watch topics (for example `mosquitto_sub -v -t 'wiot/#'`). Payloads are encrypted except gateway presence, so the client shows topics, timing and retained flags.
* A PC running the Routing Project server against **bench databases, not production data**. The server creates `routing.db` with the first routing message.

### 2.1 Bench tools

**Neighbour filter** (firmware, `APP_ROUTING_BENCH_TOOLS 1` in `AppConfig.h` or as a build flag; bench images only). On the debug console, outside the `config` menu:

| Typed | Effect |
|---|---|
| `ignore` | shows the list: `route_bench_filter ignore=1,22 ignored=37 bench_build=1` (`ignored` = frames dropped since the last change) |
| `ignore 1 22` (or `ignore 1,22`) | replaces the list: up to 8 addresses, 1–1022; saved in EEPROM at once, kept across resets |
| `ignore none` | empties the list |

Every boot prints the list (`route_bench_filter … bench_build=1`), so a capture always shows how each board was set. A board that ignores neighbours also prints the line when its `ignored` count changes.

**Log capture and analysis** (`tools/routing_bench/bench_log.py`, Python 3 with `pyserial`):

```text
python tools/routing_bench/bench_log.py capture --port G1=COM7 --port G2=COM8 --port R1=COM5 --port R2=COM9 --port S1=COM6 --port S2=COM10 --port S3=COM11
```

* Writes `bench_logs/<date>_<time>/combined.log` (every board, one PC clock, millisecond stamps) and one file per board. The folder is ignored by git.
* Lines typed while it runs go to the boards: `S1 ignore 1 2 22`, `all ignore none`, `S1 config`. `mark R1 power off` writes a note into the log at that moment: mark every manual action (power off, reset, access point off). `quit` stops.
* A board whose adapter is unplugged is retried every 2 s; its lines continue when it returns.
* Unattended soak (B11): add `--duration 86400 --quiet`.

```text
python tools/routing_bench/bench_log.py analyze bench_logs/<date>_<time> --json report.json
```

The report gives, per test run:
* boards with role, address, boots, unexpected resets and filter;
* uplink delivery per node (`status_tx` on the node, the first `route_rx` at any gateway; the last minute counts as in flight) with duplicates;
* uplink latency by hop count (p50, p95, max);
* gateway command round trips (`route_cmd_queued` → `reply_rx`) and the commands without a reply;
* sleeping nodes: warm wakes, cold starts and report time after each wake;
* parent changes and losses, drops by reason, expiries, failures, flash outbox use, the last `route_stats` of every board, and the marks.

Its latency is measured from the moment the node hands the report to routing until a gateway delivers it. The Wi-Fi and broker delay to the server comes on top (B3.4).

## 3. Firmware and settings

### 3.1 Build

* Build from the Routing Project, branch `routing`. **Commit the routing work before flashing**, so each result names a commit. Record `git rev-parse --short HEAD` on the results sheet.
* Keep full debug for the whole bench: `APP_ENABLE_DEBUG true`, `APP_DEBUG_LITE false`. In full debug, nodes print `route_stats` every 5 s and gateways every 5 s with the heartbeat log.
* Bench images: `APP_ROUTING_BENCH_TOOLS 1` (section 2.1). One image per role serves every board; addresses and filters are set per board from the console.
* Use the routing defaults unless a test says otherwise:

| Setting | Default | Where |
|---|---|---|
| Air rate | 4.8 kbps | `AS32_AIR_RATE_CODE` under `APP_LORA_ROUTING` |
| Channel | 433 MHz (CHAN `0x17`) | `AS32_FREQUENCY_MHZ` |
| Beacon interval | 90 s ±10 % | console 26, `APP_ROUTING_BEACON_SECONDS` |
| Hop limit | 6 (1–7) | console 25 |
| Command lifetime (gateway) | 1800 s | console 27 |
| Topology report (gateway) | 300 s | console 28 |
| ACK timeout | 600 ms after the frame left the radio | `Routing::Config::ackTimeoutMs` |
| Parent silence before a failing parent is dropped | 100 s | `parentSilenceMs` |
| Receive window of a sleeping node after its ACKed report | 2 s | `receiveWindowMs` |
| Message lifetime | 10 min (sleeping node: 3 beacon intervals) | `messageLifetimeMs` |
| Reverse route lifetime | 30 min | `reverseRouteLifetimeMs` |
| Gateway heartbeat | 60 s, retained | `APP_GATEWAY_HEARTBEAT_SECONDS` |
| MQTT keepalive | 45 s; the broker sends the Last Will about 68 s after a silent loss | `kMqttKeepAliveSeconds` |
| Network ID | low byte of `APP_LORA_NETWORK_ID` (default `0x4547`, so 71); must be 1–254, the same on every device | |

### 3.2 Per-device settings

Set them through the serial console (type `config` within 2.5 s of boot) or at build time, and write them on the results sheet:

* node ID or gateway ID (unique, 1–1022);
* router option (R1, R2);
* power mode: routers NORMAL; S3 controller and LoRa POWER_DOWN with a sleep of 300 s;
* company, region and broker on the gateways (the same for G1 and G2);
* transmission period 60 s on S1, S2, R1 and R2 (STRAN from the server, or the console).

## 4. How to read the logs

The routing lines come from the `LORA` log module. Their fields:

| Line | Meaning |
|---|---|
| `route_start role= address= network= air_bps= hop_limit= beacon_s= sleepy= warm= parent=` | engine started. `warm=1 parent=N`: a sleeping node resumed with its stored parent |
| `route_neighbour_inactive neighbour=` / `route_neighbour_active neighbour= rank=` | a neighbour was dropped (3 missed beacons or failed transactions) / it recovered (3 of its last 4 beacons heard). A newly heard neighbour is usable at once and prints no line. |
| `route_parent parent= rank=` / `route_parent_lost parent=` | parent chosen; `rank` is this device's **own** new rank (parent's rank + 1) / parent lost |
| `route_rx origin= seq= type= via= hops_left=` | a message for this device arrived (gateway: an uplink; node: a command) |
| `route_flood origin= seq= hops_left=` | a broadcast or no-route command was flooded on |
| `route_mailbox child= held` / `released` | a command for a sleeping child is held / sent in its receive window |
| `route_drop origin= seq= type= peer= reason=` | message dropped. Reasons: 1 queue full, 2 hop limit, 3 no route, 4 expired, 5 loop, 6 reassembly, 7 refused by the application |
| `route_expired origin= seq= type=` | lifetime ran out |
| `route_stats parent= rank= neighbours= queue= sent= rx= retries= forwarded= delivered= drops=a/b/c parent_changes= traffic_lost=` | counters; drops = queue full / no route / expired |
| `route_topology_published`, `route_traffic_published` | gateway reports sent to MQTT |
| `route_cmd_queued target= request= bytes= result=` | gateway queued a server command into the routing engine |
| `route_delivery_dropped`, `route_counter_save_failed` | always a failure: report it |

Message types in `type=`: 1 DATA, 2 CMD, 3 CMD_RESULT, 4 BEACON, 5 STATUS, 6 ACK. Rank: gateway 0, a node under the gateway 1, and so on.

Application lines used below:

* node: `status_tx node= bytes= stage=lora_transport_accepted` (report handed to routing), `reply_tx`, `sleep_deferred reason=RTC_UNTRUSTED`;
* gateway: `reply_rx`, `heartbeat`, `gateway_presence online connection=`, `gateway_outbox recovering capacity=` (or `gateway_outbox unavailable: no SPI flash`), `outbox_stored source= bytes= pending=`, `outbox_published source= sequence= left=`, `outbox_store_failed`, `mqtt_recovery`, `command_queued`, `command_rejected`.

MQTT topics (prefix `wiot/<company>/<region>`):

| Topic | From | Content |
|---|---|---|
| `<prefix>/<node>/data` | gateway | node uplinks |
| `<prefix>/<node>/cmd_result` | gateway | command results (CMD_RESULT) |
| `<prefix>/gateway/<gw>/status` | gateway | heartbeat, retained, with routing health and outbox counts |
| `<prefix>/gateway/<gw>/presence` | gateway / broker | plain text `online` (retained), Last Will `offline` (retained) |
| `<prefix>/gateway/<gw>/topology` | gateway | topology pages, every 300 s |
| `<prefix>/gateway/<gw>/traffic` | gateway | hop records, batched every 2 s |
| `<prefix>/gateway/<gw>/cmd/<node>` | server | command to one node through this gateway |
| `<prefix>/gateway/<gw>/broadcast` | server | command to all nodes |

## 5. Tests

Run them in order: each one assumes the previous ones passed. Keep `bench_log.py capture` running for every test and `mark` each manual action; the delivery, latency, command, wake and event figures of B2–B11 come from `bench_log.py analyze` on that capture (section 2.1). "Latency" always means between the timestamps of the one-PC capture.

### B0 — Pre-flight

| ID | Procedure | Pass |
|---|---|---|
| B0.1 | Flash every board. Record the commit, the build profile and the settings of section 3.2. | every board boots; `route_start` shows the expected role, address, network 71 (or the site value), `air_bps=4800`, `hop_limit=6`, `beacon_s=90` |
| B0.2 | Serial console on each role: options 24–28 are shown where they apply (router on nodes; command lifetime and topology on gateways). | values match the sheet |
| B0.3 | **Radio module setting.** Build a one-time image with `AS32_AUTO_APPLY_CONFIG 1` (command `AS32_CMD_WRITE_SAVE`) and boot every module with it once. The debug console shows `AS32 auto-config enabled.` and then `AS32 runtime readback at UART 9600:` followed by six bytes. Flash the normal image afterwards (auto-apply 0), so the module memory is not written on every boot. The vendor tool can be used instead; then read the module back the same way. | readback `C0 00 00 1B 17 40` on every module: address 0000, SPEED `1B` (8N1, UART 9600, **air 4.8k**), CHAN `17` (433 MHz), OPTION `40` (transparent, push-pull, wake 250 ms, power MAX; `43` = LOW). Record each module's bytes. |
| B0.4 | Server and broker up; log in with a supervisor account; open the Routing tab. Optional dry run without hardware: `python routing_demo.py` (temporary databases; needs the WIOT_*_PASSWORD variables from its header). | Routing tab opens, empty for the bench region |
| B0.5 | STIME to every node from the server. | no `sleep_deferred reason=RTC_UNTRUSTED` afterwards |

### B1 — Radio timing at 4.8 kbps (replaces the planning model of 6.2)

The engine's airtime model at 4.8 kbps was scaled from the 2.4 kbps planning model: 50 ms + 1.67 ms per byte, so a Status frame (82 B) takes about 190 ms and a full 240 B frame about 450 ms. The module's UART runs at 9600 baud (about 1.04 ms per byte), and that part does not get faster with the air rate. B1 measures the real values.

Setup: G1 and S1 only, 2–5 m apart, power MAX. Logic analyser channels:

1. S1 MCU→module TXD
2. S1 AUX
3. G1 module→MCU RXD
4. G1 MCU→module TXD (the ACK)
5. G1 AUX
6. S1 module→MCU RXD

| ID | Measure (at least 50 samples per frame type: ACK, beacon, Status, a 240 B telemetry fragment) | Record / pass |
|---|---|---|
| B1.1 | **Frame time:** first byte into the sender module → last byte out of the receiver module. | Fit `base + per_byte × bytes`. Compare with 50 ms + 1.67 ms/B. |
| B1.2 | **Detection delay:** first byte into the sender → receiver AUX falls or its first byte appears. The simulator assumes listen-before-talk only sees a frame after 200 ms. | record min / typical / max |
| B1.3 | **ACK round trip:** the sender's AUX rises after its frame (frame on air finished) → the first ACK byte reaches S1. | worst case ≤ 450 ms (75 % of the 600 ms ACK timeout). Otherwise raise `ackTimeoutMs` and re-run B2. |
| B1.4 | **Hop range at 4.8 kbps**, line of sight outdoors, power MAX. Then the same at 2.4 kbps for comparison. 100 Status reports per distance; read delivery and retries from `route_stats`. | record the largest distance with ≥ 99 % delivery and a median of 0 retries. This sets the router spacing for the pilot. |

Send the B1 numbers back to development. They update design 6.2, the airtime model in `RoutedLoraLink.cpp` (`engineConfig()`), the simulator, and the scale report (`tests/routing/run_tests.ps1 -Scale`).

### B2 — One hop: discovery and reports (FS1, FS2)

| ID | Procedure | Expected | Pass |
|---|---|---|---|
| B2.1 | Power G1, then S1 and S2 (all in range). | S1: `route_parent parent=1 rank=1` after G1's first beacon | parent chosen within 2 beacon intervals (3 min) |
| B2.2 | Let S1 and S2 report every 60 s for 30 min. | each `status_tx` is followed by `route_rx origin=11 type=5 via=11` on G1, then the reading on the server | 100 % of reports on the server; no `route_drop`; latency `status_tx` → G1 `route_rx` p50 ≤ 1.5 s, p95 ≤ 5 s |
| B2.3 | Routing tab after 10 min. | G1, S1 and S2 on the map, 1 hop each, links drawn, traffic animated; topology refreshed every 5 min | map matches the bench |
| B2.4 | Compare server rows with the `status_tx` count per node. | no duplicate rows (a lost ACK causes a resend, and the gateway's duplicate cache must drop it: FS3) | 0 duplicates |

### B3 — Two and three hops (FS2)

| ID | Procedure | Expected | Pass |
|---|---|---|---|
| B3.1 | Arrange G1 – R1 – S1 (section 1.1). | R1 `route_parent parent=1 rank=1`; R1 beacons within 10 s of having a parent; S1 `route_parent parent=21 rank=2`; G1 logs `route_rx origin=11 … via=21` | S1 reaches the tree within 3 min of power-up; tab shows 2 hops |
| B3.2 | S1 and S2 behind R1, 60-s reports, 1 h. | R1 `forwarded` grows by the children's reports | 100 % delivery; p50 ≤ 2 s and p95 ≤ 6 s from `status_tx` to G1 `route_rx`; retries per message ≤ 1 |
| B3.3 | Chain G1 – R2 – R1 – S1 (R1 out of G1's range). | S1 rank 3, 3 hops on the tab | 100 % delivery over 30 min; p95 ≤ 8 s |
| B3.4 | Note the server receipt time of the readings in B3.2. | gateway publish adds the Wi-Fi/broker delay | record p50 / p95 from `status_tx` to the server |

### B4 — Commands (FS7, FS8)

Use harmless commands: STRAN (transmission period), SRATE (sampling period), STIME. Watch the MQTT client to see which gateway topic the server used.

| ID | Procedure | Expected | Pass |
|---|---|---|---|
| B4.1 | STRAN to S1 (2 hops) from the server. | server publishes on `<prefix>/gateway/1/cmd/11`; G1 `route_cmd_queued target=11`; S1 `route_rx origin=1 type=2`, applies it, `reply_tx`; G1 `reply_rx`, published on `<prefix>/11/cmd_result`; server shows the result | result within 5 s at 2 hops, 8 s at 3 hops; command applied once |
| B4.2 | Repeat 20 times at 1, 2 and 3 hops. | | 20/20 at each depth; record p50 / p95 of the round trip |
| B4.3 | Broadcast (all nodes) from the server. | `<prefix>/gateway/<gw>/broadcast`; routers log `route_flood`; every node applies it once and replies, spread over up to 30 s | all replies within 45 s; no node applies it twice |
| B4.4 | Power S2 off, send STRAN to S2, power S2 on after 2 min. | the command waits in the network | delivered and applied after S2 rejoins (within the 30-min lifetime) |
| B4.5 | Power S2 off, send a command, leave S2 off for 35 min. | `route_expired … type=2` after the lifetime | the command is not executed when S2 comes back |
| B4.6 | With G1 and G2 both up, send to a node G2 heard last (move or shield as needed). | server picks the gateway that heard the node within 3 report periods (5.5) | command published on the G2 topic and delivered |

### B5 — Weak links, router and gateway failure (FS4, FS5, FS6)

| ID | Procedure | Expected | Pass |
|---|---|---|---|
| B5.1 | Weak link: move or shield S1 until its link to R1 loses frames, with R2 also reachable. | retries grow in `route_stats`; S1 keeps R1 or moves to R2; no message lost | ≥ 99 % delivery during the test; no `route_drop reason=5` (loop) |
| B5.2 | **Router failure:** S1 uses R1, R2 is reachable; power R1 off. | S1's next report goes through R2 after two failed tries to R1 (a few seconds); after 3 failed transactions and 100 s of silence, `route_parent_lost parent=21`, then `route_parent parent=22 rank=2` | no report lost (server sequence continuous); parent change within 5 min; time to the first delivery through R2 recorded |
| B5.3 | Power R1 on again. | R1 rejoins (`route_start`, `route_parent`); S1 may stay with R2 | no loop (`reason=5`), no duplicates on the server |
| B5.4 | **Gateway failure:** R1 hears G1 and G2; power G1 off. | R1 changes parent to G2 within 5 min; readings arrive through G2; the server marks G1 `gateway_offline` ("MQTT connection lost (Last Will)") about 68 s after power-off | no reading lost; alarm within 2 min; it clears when G1 is back |
| B5.5 | Commands while G1 is off. | server uses G2 once G2 has heard the node | B4.1 passes through G2 |

### B6 — Sleeping node (5.6)

S3 in RTC_PERIODIC, sleep 300 s, parent R1, R2 reachable. Do B0.5 (STIME) first.

| ID | Procedure | Expected | Pass |
|---|---|---|---|
| B6.1 | First boot. | cold start: `route_start … sleepy=1 warm=0`, waits for a beacon, reports, sleeps | first report within 3 min |
| B6.2 | 30 wakes (2.5 h). | every wake: `route_start … sleepy=1 warm=1 parent=21`, report at once, no beacon wait | report on the server within 15 s of each wake; 30/30; no sequence jump at the server (a warm wake writes no EEPROM and keeps its counter; the server would show "rebooted" otherwise) |
| B6.3 | **Mailbox command:** send STRAN to S3 while it sleeps. | R1 `route_mailbox child=13 held`; on the next wake, after S3's report is ACKed, `released`; S3 applies it and its `reply_tx` goes out before it sleeps | applied on the first wake after sending; result on the server |
| B6.4 | **Dead stored parent:** while S3 sleeps, power R1 off. | at wake S3 tries R1, fails, and its report is carried by R2; S3 then takes R2 as parent; next wakes show `parent=22` | that wake's report still arrives (allow up to 1 min); later wakes report within 15 s |
| B6.5 | **No route at all:** power off both routers and both gateways for one wake. | S3 stays awake at most 3 beacon intervals (270 s), then sleeps; the report is lost or sent at the next wake | S3 never stays awake longer than 5 min; it recovers when the routers return |
| B6.6 | **Crash reset:** press RESET on S3 while awake. | cold start (`warm=0`): the warm word is used only after a scheduled wake | normal reports continue |
| B6.7 | Current: sleep current and awake time per wake. Compare with the legacy RTC_PERIODIC build on the same board. | | sleep current within 10 % of legacy; awake time per wake recorded (typical and max) |

### B7 — Reboots and power cuts (FS9, FS10)

| ID | Procedure | Expected | Pass |
|---|---|---|---|
| B7.1 | **Router reboot:** RESET on R1 with S1 and S2 behind it. | children switch to R2 or wait; R1 rejoins; R1's sequence jumps 101–200 ahead (never reused), so its new messages are not taken for duplicates | no reading lost; R1 back in the tree within 3 min; tab shows R1 "rebooted" for 1 h |
| B7.2 | **Site power cut:** all devices on one switched strip; off 30 s, on. | gateways start beaconing at random points (no common start); the tree re-forms | all nodes back within 5 min; no retry storm (retries per message ≤ 2 in the first 10 min) |
| B7.3 | **Gateway reboot:** RESET on G1 and send a command right after it reconnects. | the gateway lost its reverse routes, so the command is flooded (`route_flood` on the routers) | command delivered |
| B7.4 | Check the delivery ratio after B7.1–B7.3 against the server's stored readings. | each reboot is counted once under "reboot jumps" in the inspector, not as missing messages (section 0, item 5) | the tab's delivery ratio equals the true value; reboot jumps = number of resets |

### B8 — MQTT outage and the flash outbox (5.7)

G1 with the S25FL064L, S1, S2 and R1 reporting every 60 s through G1. At boot G1 logs `gateway_outbox recovering capacity=8192`.

| ID | Procedure | Expected | Pass |
|---|---|---|---|
| B8.1 | Switch the access point off for 10 min. | broker sends G1's Last Will `offline` (server alarm); G1 logs `outbox_stored source=… pending=N` for each uplink; nodes keep getting ACKs | no `route_drop reason=1` (queue full) anywhere; `pending` counts up (about 30) |
| B8.2 | Switch the access point on. | `gateway_presence online`; `outbox_published … left=N` down to 0, oldest first, one per loop pass after fresh uplinks | every stored reading on the server, in order, with its original sample time, no duplicates; heartbeat `outbox_pending` 0, `outbox_dropped` 0 |
| B8.3 | Outage again; after 10 stored uplinks power-cycle G1; then restore the access point. | records survive the reset (recovery scans 32 slot headers per loop pass) | all stored readings published after the reboot |
| B8.4 | Outage of 2 h (about 360 uplinks). | | all published; G1 stays responsive (ACKs, heartbeat log) during the drain |
| B8.5 | Optional: G1 without the chip (`APP_ENABLE_SPI_FLASH=true`, chip removed while off). | `gateway_outbox unavailable: no SPI flash`; uplinks wait in RAM as before | no reset loop; readings resume after reconnect (some loss is expected) |

### B9 — Serial console routing settings (5.9)

| ID | Procedure | Pass |
|---|---|---|
| B9.1 | Node: set router on (24) with power NORMAL, save, reboot. | `route_start role=router` |
| B9.2 | Node: router on with controller POWER_DOWN. | rejected: "A router listens all the time: it runs the NORMAL power profile." |
| B9.3 | Hop limit 0 or 8; beacon 5 or 4000 s; topology 30 or 4000 s; command lifetime 30 s. | rejected: "Routing setting out of range." |
| B9.4 | Node ID 1023 or network low byte 0 / 255. | rejected with the address or network message |
| B9.5 | Gateway: command lifetime 600 s, topology 120 s; save, reboot. | topology every 2 min (`route_topology_published`); a command to a node that is off expires after 10 min |
| B9.6 | A board with a settings record saved by the pre-routing firmware: flash the routed firmware. | old settings kept; routing values at their defaults |

### B10 — Routing tab (10.3)

| ID | Check | Pass |
|---|---|---|
| B10.1 | Map: devices, parent links, hop counts, roles, against the physical bench after each topology change in B3, B5 and B7. | matches within one topology period (5 min) |
| B10.2 | Live traffic: animation of hops while S1 reports; frame list shows origin, hops and target. | each report visible within 5 s |
| B10.3 | Inspector on S1, R1 and G1: counters, parent history, alarms. On G1: presence, flash outbox lines. | values match `route_stats` and the heartbeat |
| B10.4 | Alarms: `gateway_offline` (B5.4, B8.1), `silent` (a node off for 30 min), `orphaned` (a node with no parent), `low_battery` if voltage is reported. | raised and cleared as the condition starts and ends |
| B10.5 | Replay of the last hour. | the B5.2 parent change shows in the replay |
| B10.6 | KPIs: nodes online, average hops, delivery ratio, hop failures, drops, router queue peak. | match the logs |

### B11 — 24-hour soak

The whole bench, S1, S2, R1 and R2 at 300 s, S3 sleeping 300 s, G1 and G2 up. No manual action during the run except one planned router power-off of 10 min in the middle.

| KPI | Target |
|---|---|
| Delivery per node (server readings ÷ `status_tx` lines) | ≥ 99.5 %, 100 % expected on a quiet bench |
| Latency `status_tx` → server, by hop count | p95 ≤ 10 s |
| Unplanned resets (boot lines, reset counters) | 0 |
| `route_drop` reason 5 (loop) / reason 1 (queue full) | 0 / 0 |
| Router queue peak (tab KPI) | ≤ 5 (alarm at 18) |
| Retries per message | ≤ 1 on average |
| Sleeping node | every wake reported; awake time per wake stable |
| Gateway | heartbeat every 60 s, topology every 300 s, no `gateway_event_queue_full` or `command_queue_full` |
| Commands: STRAN to each node every 2 h | 100 % results |

### B12 — Routed and legacy devices on one channel (optional)

| ID | Procedure | Pass |
|---|---|---|
| B12.1 | Legacy pair L1/LG at its default 2.4 kbps, routed bench at 4.8 kbps, same channel, 1 h. | both networks deliver normally |
| B12.2 | Legacy modules set to 4.8 kbps as well, 1 h. | the routed devices ignore legacy frames and the legacy devices ignore routed ones: no false deliveries, no resets. A site is still never mixed. |

## 6. Exit criteria (design section 12)

| Phase | Bench exit | Tests |
|---|---|---|
| 2. Uplink | leaf → router → gateway → server | B2, B3 |
| 3. Downlink | commands reach 2-hop and sleeping nodes | B4, B6.3 |
| 4. Routing tab | live bench network shown correctly | B10 |
| 5. Robustness | flow scenarios 5, 6, 9, 10 on the bench | B5.2, B5.4, B7.1, B7.2, B8, B11 |

B1 has no pass or fail apart from B1.3: its numbers replace the planning model.

## 7. Results sheet

### 7.1 Devices

| Label | Address | Board / serial | Module # | Readback bytes (B0.3) | Commit | Power mode | Report period | Notes |
|---|---:|---|---|---|---|---|---|---|
| G1 | 1 | | | | | | | |
| G2 | 2 | | | | | | | |
| R1 | 21 | | | | | | | |
| R2 | 22 | | | | | | | |
| S1 | 11 | | | | | | | |
| S2 | 12 | | | | | | | |
| S3 | 13 | | | | | | | |

### 7.2 Radio timing (B1)

| Frame | Bytes | Samples | Frame time min / typ / max | Detection delay | ACK round trip max |
|---|---:|---:|---|---|---|
| ACK | | | | | – |
| Beacon | | | | | – |
| Status | 82 | | | | |
| Telemetry fragment | 240 | | | | |
| **Fit** | base = ___ ms | per byte = ___ ms | | | |

| Air rate | Distance | Delivered / sent | Median retries | Notes |
|---|---|---|---|---|
| 4.8 kbps | | | | |
| 2.4 kbps | | | | |

### 7.3 Test log

| ID | Date | Tester | Setup notes | Result | Measured values | Log files | Issue |
|---|---|---|---|---|---|---|---|
| | | | | Pass / Fail | | | |

Keep the full timestamped console captures of every device for each failed test, together with the MQTT client output and a screenshot of the Routing tab.
