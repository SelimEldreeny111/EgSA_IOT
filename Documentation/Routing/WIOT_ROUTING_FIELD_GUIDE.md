# WIOT LoRa routing: field deployment and configuration guide

Revision 1, 6 December 2026. Applies to the routed Arduino firmware and the v1.31 server in the Routing Project (`IOT/Routing Project`, branch `routing`, commit `6b609eb`).

This guide answers three questions:

1. **What is configured today**, where each setting lives, and what each device needs (sections 3 and 4).
2. **How to take routing from the bench to a real site:** bench, range survey, site plan, installation, pilot acceptance (sections 5 to 9).
3. **How to run and troubleshoot a routed site** (sections 10 to 13).

Companion documents:

* [WIOT_ROUTING_DESIGN.md](WIOT_ROUTING_DESIGN.md) explains how routing works and why. Section numbers in brackets, such as (5.6), point to it.
* [WIOT_ROUTING_BENCH_TEST_PLAN.md](WIOT_ROUTING_BENCH_TEST_PLAN.md) holds the first hardware tests (B0 to B12), the bench tools and the log line reference.

> **Status on 6 December 2026.** Everything has been verified on the PC only:
> * unit tests;
> * 64 simulator scenario checks under 300 random seeds, and the scale report;
> * server tests;
> * clean builds of every role.
>
> **Nothing has run on real radios yet.** The bench (stage 1) comes before any field work. The CubeIDE firmware has no routing, so every device of a routed site runs the Arduino firmware.

## 1. The test ladder

| Stage | Where | Goal | Exit | Status |
|---|---|---|---|---|
| 0. Host tests | PC | the code does what the design says | every suite passes | done, 3 Dec 2026 |
| 1. Bench | lab | the firmware works on real boards and radios; real radio timing measured | bench plan section 6 | **next** |
| 2. Range survey | the real site, outdoors | the longest reliable hop at 4.8 kbps with the real antennas and heights | a spacing table per link type (section 6) | after stage 1 |
| 3. Site plan | desk and site walk | positions, addresses, report periods | plan reviewed (section 7) | |
| 4. Install and commission | site | every device joined and checked | commissioning sheet complete (section 8) | |
| 5. Pilot acceptance | site, 7 days | KPIs and failure drills pass | section 9 | |
| 6. Operation | server | monitoring, alarms, maintenance | (section 10) | |

Do not skip stage 1:
* B1 replaces the planning airtime model with measured values.
* B1.3 can change the ACK timeout, which every device must share.

## 2. How routing works, in one page

The network is a tree of LoRa radios rooted at one or more gateways.

| | Sensor node | Router | Gateway |
|---|---|---|---|
| Senses and reports | yes | yes | no |
| Forwards for others | no | yes | ends the radio path, publishes to MQTT |
| Sends beacons | no | yes, every 90 s once it has a parent | yes, every 90 s, rank 0 |
| Radio | may sleep between reports (RTC_PERIODIC) | always on: NORMAL power only | always on |
| Power supply | battery possible | permanent: mains or solar | permanent, plus Wi-Fi or GSM backhaul |

**A reading's path**

1. The node hands its STATUS report to routing, which sends it to the node's **parent**: the neighbour with the lowest **rank**. A gateway has rank 0, a router under the gateway rank 1, and so on.
2. Every hop answers with an **ACK**. If the ACK does not arrive within 600 ms after the frame left the radio, the node sends once more, then tries the next neighbour.
   * A message gets at most 8 transmissions.
   * Its lifetime is 10 minutes.
3. The gateway ACKs once the frame is stored. It then publishes it on `<prefix>/<node>/data`, the same topic a single-hop node uses today.
4. The server stores the reading. The STATUS also carries the node's routing state (parent, rank, neighbours, counters), and the Routing tab draws the tree from it.

**A command's path**

1. The server publishes on `<prefix>/gateway/<gw>/cmd/<node>`, choosing the gateway that heard the node last.
2. That gateway follows its reverse route, learned from the node's own uplinks. Each router does the same.
3. Where no route exists, the command goes out as a bounded flood.
4. The node executes it once (its request ID cache stops repeats). The result comes back on `<prefix>/<node>/cmd_result`.
5. A command lives 30 minutes by default (gateway option 27).

**Self-healing**

* A neighbour is dropped after 3 missed beacons (about 4.5 minutes) or 3 failed hops. A parent with no better alternative is dropped after 100 s of silence.
* **A router dies:** its children's next report goes through another neighbour within seconds, and they pick a new parent within about 2 to 5 minutes.
* **A gateway dies:** routers move to another gateway on the same network. The server raises "gateway offline" when the broker sends the gateway's Last Will, about 68 s after a silent loss.
* **A device reboots:** its message counters jump 101 to 200 ahead. Nothing it sends is then mistaken for old traffic, and the server counts a reboot, not lost messages.

**Sleeping nodes**

1. A sensor in RTC_PERIODIC wakes and reports at once through its stored parent, without waiting for a beacon.
2. It listens for 2 s, in case a command is waiting in its parent's mailbox.
3. Then it sleeps again. A command sent while it sleeps waits at the parent until its next wake.

## 3. Your configuration

### 3.1 Where settings live

| Layer | Place | What it holds | How to change it |
|---|---|---|---|
| Build defaults | `Node/IoT_Node_Encrypted/src/config/AppConfig.h`, or `-D` build flags (3.4) | role, routing on/off, modem, power profile, flash chip, debug, routing defaults | rebuild |
| Private site file | `src/config/AppConfig.cpp` and `src/config/AppSecrets.h` (not in git) | Wi-Fi SSID and password or APN, broker host, MQTT credentials (TLS only), AES key | edit, then rebuild |
| Saved device settings | EEPROM, written by the serial console | IDs, network ID, company and region, broker, periods, power profile, sensors, routing options 24 to 28 | console, one board at a time |
| Radio module | inside each AS32 module | air rate, channel, UART speed, TX power | set once per module (3.6) |
| Server | the v1.31 server folder, including `routing_store.py` | broker, accounts, Routing tab thresholds | server administrator |

**How to use the console:**
* Open it with a USB-UART on PA2/PA3 at 115200 8N1.
* Type `config` and Enter: within 2.5 s of boot, or at any time later.
* Enter an option number, then the new value.
* `save` stores and verifies the settings, then restarts the board.

A saved console value overrides the build default.

**Check this line after every flash and every settings change.** Each boot prints what the routing engine actually uses:

```text
route_start role= address= network= air_bps= hop_limit= beacon_s= sleepy= warm= parent=
```

### 3.2 Build defaults today (`AppConfig.h` at `6b609eb`)

`AppConfig.h` stays the bench configuration (your decision of 27 Nov 2026). The "Default today" column is what an unmodified build gets. The "Field" column is what a site device needs.

**Identity and role**

| Setting | Default today | Meaning | Field |
|---|---|---|---|
| `APP_ROLE` | `APP_ROLE_LORA_GATEWAY` (2) | 1 = sensor node, 2 = gateway | per device type (3.3) |
| `APP_UPLINK` | `APP_UPLINK_MQTT_DIRECT` (1) | 2 = LoRa to the gateway | `2` on every routed sensor and router |
| `APP_NODE_ID` | 2 | sensor address; 1 to 1022 with routing | console option 1, per board |
| `APP_GATEWAY_ID` | 1 | gateway address, 1 to 1022 | console option 19, per gateway |
| `APP_LORA_NETWORK_ID` | `0x4547` | routing uses the **low byte only**: 0x47 = network 71 | one value per site, low byte 1 to 254 (3.5); console option 14 |
| `APP_MQTT_COMPANY` / `APP_MQTT_REGION` | `Company_1` / `Region_1` | MQTT prefix `wiot/Company_1/Region_1` | console options 2 and 3 on gateways |

**Routing**

| Setting | Default today | Meaning | Field |
|---|---|---|---|
| `APP_LORA_ROUTING` | 1 | 1 = routed tree (protocol v5); 0 = legacy single-hop "EG" | 1 on every device of the site |
| `APP_LORA_ROUTER` | 0 | 1 = this sensor node also forwards | build 0, then set per board with console option 24 |
| `APP_ROUTING_HOP_LIMIT` | 6 | 1 to 7 | 6 (console option 25) |
| `APP_ROUTING_BEACON_SECONDS` | 90 | 10 to 3600; the same on every device | 90 (console option 26) |
| `APP_ROUTING_COMMAND_LIFETIME_SECONDS` | 1800 | gateway only; must outlast the longest sleep | longest sleep + at least 5 min (console option 27) |
| `APP_ROUTING_TOPOLOGY_SECONDS` | 300 | gateway topology report | 300 (console option 28) |
| `APP_ROUTING_BENCH_TOOLS` | 0 | bench neighbour filter | **always 0 on a site** |
| `APP_LORA_COORDINATED`, `APP_LORA_GATEWAY_WOR_TX` | forced to 0 under routing | routing uses neither gateway grants nor Wake-on-Radio transmit | (nothing to set) |

**Backhaul and storage**

| Setting | Default today | Meaning | Field |
|---|---|---|---|
| Modem | `USE_ESP8266` | gateway backhaul; `-DUSE_SIM800` for GSM | per gateway |
| `APP_MQTT_USE_TLS` | false | in plain TCP the gateway connects **without** a username and password (3.7) | depends on the broker |
| `APP_ENABLE_SPI_FLASH` | false | the S25FL064L holds the gateway's flash outbox (8192 uplinks) | true on gateways that have the chip |
| `APP_ENABLE_GATEWAY_HEARTBEAT` | true, every 60 s | retained heartbeat with routing health | keep |

**Power, periods and sensors**

| Setting | Default today | Meaning | Field |
|---|---|---|---|
| `APP_CONTROLLER_POWER_MODE`, `APP_LORA_POWER_MODE` | NORMAL, NORMAL | both POWER_DOWN = RTC_PERIODIC (sleeping sensor) | NORMAL on gateways and routers |
| `APP_POWER_SLEEP_SECONDS` | 20 | RTC_PERIODIC wake interval, which is also its report period | 600 (console option 7) |
| Sampling / transmission period | 10 s / 15 s | always-on sensors | transmission 600 s (console option 5 or STRAN); **never below 300 s** (section 4) |
| RS485 sensors | all four off | TUF, Supmea, HNDA, Sondas | as fitted (console options 8 to 11) |

**Console and debug**

| Setting | Default today | Meaning | Field |
|---|---|---|---|
| `APP_ENABLE_SERIAL_CONFIG` | true | the `config` console | true: IDs are set per board with it |
| `APP_ENABLE_DEBUG` / `APP_DEBUG_LITE` / `APP_DEBUG_RAW_FRAMES` | true / false / true | full debug with hex frame dumps | pilot: full debug with raw frames off; production: LITE (3.4) |

**Radio module**

| Setting | Default today | Meaning | Field |
|---|---|---|---|
| `AS32_AUTO_APPLY_CONFIG` | 0 | the firmware never writes the module | 0; set each module once (3.6) |
| `AS32_AIR_RATE_CODE` | 4.8 kbps under routing | the rate the routing engine plans with; the module must match | 4.8 kbps |
| `AS32_FREQUENCY_MHZ` | 433 (channel `0x17`) | allowed range 410 to 441 | the site channel |
| `AS32_TX_POWER_CODE` | MAX | | MAX, within the radio regulations (3.6) |

Not in this table: your copies of `AppConfig.cpp` and `AppSecrets.h`. They hold the real Wi-Fi, broker and key values, and they are never opened in this work. Check them yourself against 3.7.

### 3.3 Device profiles

Three images cover a whole site:
* a Wi-Fi gateway image;
* a GSM gateway image;
* one sensor image, used for always-on sensors, sleeping sensors and routers.

On each board you then set the address, network, role and power profile from the console.

| | Gateway, Wi-Fi | Gateway, GSM | Sensor image |
|---|---|---|---|
| Build flags | `-DAPP_ROLE=2 -DAPP_ENABLE_SPI_FLASH=true` | `-DAPP_ROLE=2 -DUSE_SIM800 -DAPP_ENABLE_SPI_FLASH=true` | `-DAPP_ROLE=1 -DAPP_UPLINK=2` |
| Console, per board | 19 gateway ID, 14 network, 2 and 3 company and region, 15 and 16 broker and port, 17 and 18 Wi-Fi, 27 command lifetime, 28 topology | the same, with 23 APN instead of Wi-Fi | next table |

Settings per board on the sensor image:

| Console option | Always-on sensor | Sleeping sensor | Router |
|---|---|---|---|
| 1 Node ID | unique, 1 to 1022 | unique | unique |
| 14 LoRa network ID | site value | site value | site value |
| 24 LoRa router | 0 (off) | 0 (off) | 1 (on) |
| 6 Power profile | 0 NORMAL | 1 RTC_PERIODIC | 0 NORMAL (required) |
| 7 Timed sleep interval | – | 600 s | – |
| 5 Transmission interval | 600 s | – (one report per wake) | 600 s |
| 4 Sampling interval | no longer than the transmission interval | – | no longer than the transmission interval |
| 8 to 11 Sensors | as fitted | as fitted | as fitted |
| 25 Hop limit / 26 Beacon interval | 6 / 90 | 6 / 90 | 6 / 90 |
| Power supply | any | battery | permanent: mains, or solar sized for an always-on radio |

The console refuses these settings:
* a router with a low-power profile;
* an address above 1022;
* a network ID whose low byte is 0 or 255.

Bench test B9 checks these rules on real boards. Until the bench confirms that a board can switch to the sleeping profile from the console, you can build it in instead: `-DAPP_CONTROLLER_POWER_MODE=1 -DAPP_LORA_POWER_MODE=1 -DAPP_POWER_SLEEP_SECONDS=600UL`.

Valve nodes, or any device that needs fast commands, stay always-on (NORMAL) or become routers.

### 3.4 Building the field images

`AppConfig.h` keeps the bench defaults, so field images take their role from build flags. The routing builds of this project were made with `arduino-cli` like this:

```powershell
arduino-cli compile --fqbn <board> --build-property "compiler.cpp.extra_flags=-DAPP_ROLE=1 -DAPP_UPLINK=2 -DAPP_DEBUG_RAW_FRAMES=false" "Node\IoT_Node_Encrypted"
```

* **`<board>`:** the board you select in the IDE today. The scratch builds used `STMicroelectronics:stm32:GenF4:pnum=BLACKPILL_F401CC`.
* **Gateway image:** use the flags of 3.3 in place of the sensor flags.
* **Arduino IDE instead:** use a per-role copy of `AppConfig.h`, then put the bench version back afterwards.
* **Record every image:** its commit (`git rev-parse --short HEAD`) and its flags.
* **Bench tools:** build with `APP_ROUTING_BENCH_TOOLS` at its default of 0.
* **Debug output:**
  * Full debug helps during the pilot, because a laptop can be plugged into any device.
  * Turn off the raw hex dumps (`APP_DEBUG_RAW_FRAMES false`) on site. They print several hundred characters per frame on routers and gateways, and the debug UART can then hold up the radio loop while it prints.
  * Production images can use `APP_DEBUG_LITE true`.

### 3.5 Addresses and network identity

**Addresses**
* Sensors, routers and gateways share one address space, 1 to 1022. Each address must be unique within a network.
* 0 is the server sink and 1023 is broadcast.
* Two devices with the same address corrupt each other's routes.

Suggested plan for a site (design section 4 suggests 1000 to 1022 for gateways):

| Range | Devices |
|---|---|
| 1–799 | sensor nodes (existing IDs of 1022 or less can stay) |
| 800–999 | routers |
| 1000–1022 | gateways |

**Network ID**
* Routing uses the low byte of console option 14 (default `0x4547`, so network 71). The option accepts decimal or `0x` hex.
* Give each site, or radio area, its own value from 1 to 254, and set the same value on every device of that site.
* Devices ignore frames from another network, but those frames still use airtime. Two sites within radio range should therefore also use different channels.

**MQTT**
* The prefix is `wiot/<company>/<region>`. All gateways of a site use the same company and region.
* Company and region allow letters, digits, `_` and `-`, up to 24 characters each.
* A gateway's MQTT client ID is `<client ID from AppConfig.cpp>-gateway-<gateway ID>`, so two gateways never clash as long as their gateway IDs differ.

### 3.6 Radio modules (AS32-TTL-1W-C)

The firmware neither writes nor reads the module settings (`AS32_AUTO_APPLY_CONFIG 0`). Set every module once, in the workshop, before it goes to site.

Expected readback: `C0 00 00 1B 17 40`

| Byte | Value | Meaning |
|---|---|---|
| 1 | `C0` | settings saved in the module |
| 2–3 | `00 00` | module address 0000 (routing addresses travel in the frame, not in the module) |
| 4 | `1B` | UART 8N1, 9600 baud, **air rate 4.8 kbps** |
| 5 | `17` | channel 23 = 433 MHz |
| 6 | `40` | transparent mode, push-pull IO, wake 250 ms, TX power MAX (`43` = LOW) |

**How to set a module**
* **With the firmware:** follow bench step B0.3. Boot once with a one-time image built with `AS32_AUTO_APPLY_CONFIG 1`, then flash the normal image.
* **With the vendor tool:** set it there, then read it back the same way.

Write each module's readback on its label and on the commissioning sheet. A module at another air rate or channel hears nothing and sends nothing anyone can hear: the device simply never finds a parent.

**Radio regulations**
* The AS32-TTL-1W is a 1 W (30 dBm) module.
* Licence-free use of the 433 MHz band is limited in most countries, often to around 10 mW.
* Before field use, check the national regulator's rules for power, duty cycle and channel. Then lower the TX power or obtain a licence, as required.
* Lower TX power shortens every hop, so run the range survey (section 6) at the power you will actually use.
* Never power a module without an antenna or a 50 Ω load.

### 3.7 Private site file (`AppConfig.cpp`, `AppSecrets.h`)

What it contains, according to the example files:

| Item | Used by | What to check |
|---|---|---|
| Wi-Fi SSID and password, or APN | gateways | the site network; can also be set per gateway with console options 17 and 18, or 23 |
| `kMqttServer` | gateways | reachable from the site; console option 15 overrides it |
| `kMqttClientId` | gateways | base of the gateway client ID (3.5) |
| MQTT username, password and credential host (`AppSecrets.h`) | gateways, **with TLS only** | see the note below |
| AES key (`WIOT_AES_KEY_BYTES`) | every node, every gateway and the server | identical everywhere |

* **MQTT login:** with `APP_MQTT_USE_TLS false`, the gateway connects without a username and password, so the broker must accept such a client. For a broker that requires a login, enable TLS (`APP_MQTT_USE_TLS true`, with its CA provisioning steps).
* **AES key:** a device with a different key is still carried by the tree, but the server cannot read its data.

### 3.8 Fixed parameters (set in code)

These values are compiled into the routing engine (`Routing::Config`). Every device of a site must agree on them, so changing one means rebuilding every device. Bench test B1 may change the ACK timeout.

**Beacons and neighbours**

| Parameter | Value |
|---|---|
| Beacon interval and jitter | 90 s ± 10 % |
| First beacon after power-on | random 0 to 90 s; a router beacons within 10 s of getting a parent |
| Neighbour marked inactive | after 3 missed beacons or 3 failed hops |
| Neighbour active again | when 3 of its last 4 beacons arrive |
| Failing parent with no better alternative | dropped after 100 s of silence |

**Sending and retries**

| Parameter | Value |
|---|---|
| ACK timeout | 600 ms after the frame left the radio, plus a 150 ms guard |
| Tries per message | 2 per neighbour, 2 rounds over the candidates, at most 8 transmissions |
| Retry backoff | random, 0.25 to 2.5 s, doubling each time |
| Jitter | own reports 0 to 1 s; forwarding 20 to 300 ms |
| Retry of buffered uplinks when there is no route | every 30 s |

**Lifetimes**

| Parameter | Value |
|---|---|
| Message lifetime | 10 min; a sleeping sensor's own messages: 3 beacon intervals (270 s) |
| Duplicate memory | 128 messages for 10 min |
| Reverse route lifetime | 30 min |

**Commands and floods**

| Parameter | Value |
|---|---|
| Replies to a broadcast | spread over 30 s |
| Flood | each router relays it 3 times within 6 s |
| Sleeping sensor's receive window | 2 s after its report is ACKed |

**Table sizes and airtime**

| Parameter | Value |
|---|---|
| Table sizes | 6 neighbours; queue of 20 (8 on a gateway); 128 reverse routes; 128 duplicate entries; 4 reassembly slots; 6 pending ACKs. Commands held for sleeping children wait in the same queue. |
| Airtime planning model at 4.8 kbps | 50 ms + 1.67 ms per byte: about 190 ms for a Status frame and 450 ms for a full 240-byte frame. Bench test B1 replaces it with measured values. |

### 3.9 Server (v1.31) routing settings

These thresholds are in `routing_store.py`.

| Node state or alarm | Rule |
|---|---|
| late | no frame for 1.5 report periods + 60 s |
| silent (alarm) | no frame for 3 report periods, and at least 30 min |
| orphaned (alarm) | the node's STATUS reports no parent |
| rebooted | for 1 h after its sequence jumps by more than 100 |
| low battery (alarm) | the reported voltage is below 3.3 V |
| router overloaded (alarm) | more than 20 children, or a queue peak of 18 or more (out of 20) |
| gateway offline (alarm) | the Last Will "offline" arrives, or 15 min pass with no topology, traffic or heartbeat |

Other server behaviour:
* **Report period:** estimated from each node's STATUS reports. Until two have arrived, 600 s is assumed.
* **Traffic history:** kept for 7 days.
* **Choice of gateway for a command**, in this order:
  1. the gateway that delivered the node's latest frame within 3 report periods;
  2. an online gateway with a live reverse route to it;
  3. the gateway named in the node's STATUS;
  4. any online gateway, which then floods the command;
  5. the last known gateway.
* **Database:** the server creates `routing.db` when the first routing message arrives.

### 3.10 Memory map (support reference)

| Location | Use |
|---|---|
| EEPROM 0–111 | Wi-Fi |
| EEPROM 128–183 | flow accumulator |
| EEPROM 192 | watchdog counter |
| EEPROM 212 | valve |
| EEPROM 232 | power counter |
| EEPROM 256 and up | saved console settings (record version 2) |
| EEPROM 1024–1039 | routing sequence counter reservations |
| EEPROM 1056 (28 B) | bench neighbour filter; read only by bench images |
| RTC backup register DR18 | sleeping sensor's warm state: parent, rank, counter |

## 4. Capacity: report periods and network size

Every device that hears the channel shares it, and each hop sends a message again. Keep the channel busy less than a quarter of the time (6.2):

```text
U = N × d × 0.6 s / P  +  (routers + gateways) × 0.2 s / 90 s        keep U ≤ 0.25
N = reporting devices, d = average hops, P = report period
0.6 s = one Status hop with its ACK in the 2.4 kbps planning model; a safe figure at 4.8 kbps until B1 measures it
```

| Devices N | Avg hops d | Report period P | U | Verdict |
|---:|---:|---:|---:|---|
| 30 | 2 | 5 min | 0.13 | comfortable |
| 100 | 2, with 2 gateways | 10 min | 0.22 | OK |
| 100 | 3 | 5 min | 0.62 | overloaded: use 15 min or more gateways |
| 200 | 3 | 15 min | 0.44 | split into 2 radio areas |
| 30 | 2 | 15 s (the bench default) | 2.4 | impossible |

Simulated delivery, from design 6.3:
* the pilot (50 sensors, 8 routers, 10-minute reports): 100 %, p95 latency 10.6 s at 2.4 kbps;
* the design limit (100 sensors, 15 routers, 15-minute reports): 100 %, p95 8 s at 4.8 kbps;
* the pilot with 1-minute reports: about 3 %.

**Rules for a site**

* **Report period:** STATUS every 10 minutes, as in the pilot. Never set a routed site below 5 minutes. Change the 15 s default on every node (console option 5 or STRAN).
* **Large data:** full telemetry at most hourly. Large replies (history, flash detail) only on request.
* **Per gateway:**
  * pilot: at most 50 sensors, 8 routers and 3 hops;
  * design limit: 100 sensors and 15 routers at 15-minute reports, and 4 hops.
* **Per router:** at most 20 children; the server alarms above that.
* **Bigger sites:**
  * Add a gateway per 100 nodes.
  * Separate channels only when the load needs them: gateways on different channels cannot take over each other's routers.
* **Sleeping sensors:**
  * The report period is the sleep interval.
  * A command waits for the next wake, so the command lifetime (option 27, default 30 min) must be longer than the sleep.
  * Reverse routes live 30 minutes. Keep sleeps at 25 minutes or less with the default settings. For longer sleeps, raise option 27 and test commands on the bench first.

## 5. Stage 1: bench

Follow [WIOT_ROUTING_BENCH_TEST_PLAN.md](WIOT_ROUTING_BENCH_TEST_PLAN.md).

**Order of work**

1. Set every module (B0.3) and flash bench images built with `APP_ROUTING_BENCH_TOOLS 1`.
2. Run B0 to B4 with the minimum set: G1, R1, S1 and S2.
3. Run B5 to B8 with the full set: 2 gateways, 2 routers, 3 sensors, one of them sleeping.
4. Run B11, the 24-hour soak.

**Tools**

* The `ignore` neighbour filter builds a multi-hop tree with every board on one table (bench plan 1.1).
* `tools/routing_bench/bench_log.py capture` records every console on one clock. `analyze` reports delivery, latency by hop count, command round trips and resets.

**Send back to development:**
* the B1 numbers: frame time, detection delay, ACK round trip, hop range;
* the `analyze` report of each test;
* any `route_drop reason=5`, `route_delivery_dropped` or `route_counter_save_failed` line.

The B1 numbers update the airtime model, the simulator and the capacity figures of section 4.

**Exit:** the criteria of bench plan section 6 are met, and the soak passes.

## 6. Stage 2: radio range survey

**Goal:** find the longest reliable hop on the real site, at 4.8 kbps, with the antennas, heights, enclosures and TX power that will be used in service. The E32/AS32 modules report no signal strength, so delivery and retries are the only measure of a link.

**Setup**

* **Fixed end:** a gateway at its planned position and height, with its backhaul up.
  * A router cannot be the fixed end on its own: it only beacons once it has a parent.
* **Mobile end:** an always-on sensor node on a battery, in its service enclosure, with its service antenna.
  * Connect a laptop to its console and run `bench_log.py capture --port M=COMx --out bench_logs/range_<point>`.
* **Report period:** with only these two devices on the channel, the node may report every 15 s. Use this only for the survey.

**At each test point**

1. Note the distance (GPS), the height of both ends, line of sight and obstacles.
2. Start a new capture for the point. If the node lost its parent while moving, wait for `route_parent`, up to 3 minutes.
3. Collect at least 40 reports, which takes 10 minutes at 15 s.
4. Measure:
   * **Sent:** the `status_tx` count from `bench_log.py analyze` on that capture.
   * **Delivered:** the readings the server stored for the node during the capture.
   * **Retries:** the last `route_stats` of the capture.
   * **Stability:** any `route_parent_lost` line.

**Grade each point**

* **Green:** 99 % or more delivered, a median of 0 retries, and no parent loss.
* **Amber:** 95 to 99 % delivered, or frequent retries.
* **Red:** below 95 % delivered, or the parent was lost.

**Link types to survey**

* gateway to router (both mounted high);
* router to router;
* router to sensor, at the sensor's real mounting. A sensor low down, in a cabinet or a pit, is usually the weakest link.
* gateway to sensor.

Repeat at least one point of each type on another day, or in other weather.

**Planning distance:** plan links at no more than about 70 % of the farthest green distance of that link type. The margin covers weather, vegetation, people and vehicles, and ageing. Compare with the line-of-sight range from B1.4, which is the best case.

Survey sheet:

| Point | Link type | Fixed end (height, mounting) | Mobile end (height, mounting) | Distance | Sent | Delivered | Retries per message | Parent lost | Grade |
|---|---|---|---|---|---|---|---|---|---|
| | | | | | | | | | |

## 7. Stage 3: site plan

**Placement rules**

1. **Gateway:** where the backhaul (Wi-Fi or GSM) is strongest, mounted high, and as central to the sensors as the backhaul allows.
2. **Two parents per sensor:** every sensor within green range (section 6, with margin) of at least two possible parents, routers or gateways. This gives the failover of B5.2.
3. **Two upstream devices per router:** every router within range of at least two devices closer to the gateway, wherever possible.
4. **Hops:** at most 3 in the pilot and 4 at the design limit. The hop limit of 6 is a safety bound, not a target.
5. **Avoid marginal links to low-rank devices.** Without signal strength, a device always prefers the lowest rank it can hear, even over a weak link. A sensor at the edge of the gateway's range picks the gateway over a strong nearby router, then retries and flaps. Fix it by placement: keep sensors either well inside gateway range or clearly outside it.
6. **Size limits:** stay within section 4 per gateway, and at most 20 children per router.
7. **Router power:** routers listen all the time.
   * Measure a router's average current on the bench.
   * Size mains or solar for continuous operation plus transmit bursts.
   * For solar, add battery reserve for several sunless days.
8. **Two overlapping gateways:** put them on the same network ID and channel, so each can take over the other's routers (B5.4).
9. **Antennas:** vertical, clear of metal, as high as practical, with the same polarisation everywhere. Keep feeder cables short.

**Outputs**

* a site map with every position;
* the address table: ID, role, location, power, and expected parent and alternate;
* the network ID and channel;
* report periods, and sleep intervals for sleeping sensors;
* the commissioning sheet of section 8, pre-filled.

## 8. Stage 4: installation and commissioning

### 8.1 In the workshop, before going to site

1. Set every radio module and record its readback, `C0 00 00 1B 17 40` (3.6).
2. Flash the field images (3.4), with `APP_ROUTING_BENCH_TOOLS 0`. Record the commit.
3. Enter each board's console settings from the address table (3.3) and `save`; the board restarts.
4. Check `route_start` on every board: role, address, network, `air_bps=4800`, `hop_limit=6`, `beacon_s=90`.
5. Label each device: ID, role, network, commit.
6. **Burn-in:** run all devices together for at least one hour with the server. On one table every sensor picks the gateway, which is fine: this only checks that every device reports and that the server shows them all.

A board that ran a bench image with a neighbour list: type `ignore none` on it before reflashing. Field images never read the list, but a later bench image would bring the old cuts back.

### 8.2 On site

**Install in this order:**
1. server and broker;
2. gateways;
3. routers, from the gateway outward;
4. sensors.

A router beacons only once it has a parent, and sensors join only through beacons. Installing from the gateway outward lets each device join as soon as it is powered.

For each device:

| Step | Check | Expected time |
|---|---|---|
| 1. Power on | `route_start` line, if a laptop is connected | at boot |
| 2. Joins the tree | `route_parent parent=<X> rank=<Y>`, with X the planned parent or alternate | within 3 min |
| 3. STIME from the server (sensors) | needed before a sensor will sleep: no `sleep_deferred reason=RTC_UNTRUSTED` | |
| 4. Routing tab | device shown with the expected parent and hop count, state ok | within one report period, or 5 min for the topology |
| 5. One command | STRAN with the site report period, from the server: a result returns, and the period is set | at the next wake for sleeping sensors |
| 6. Sheet | fill in the commissioning row | |

Commissioning sheet:

| ID | Role | Location | Commit | Module readback | Network | Parent / rank | STIME | Command result | Report period | Date, initials |
|---|---|---|---|---|---|---|---|---|---|---|
| | | | | | | | | | | |

## 9. Stage 5: pilot acceptance

Run the pilot for **7 days without firmware or settings changes**. The first 24 hours have no drills. Without a laptop on every device, the measurements come from:
* the Routing tab: delivery ratio per node, states, alarms and KPIs;
* the server's command results;
* a laptop with `bench_log.py` on one router or gateway console, for detail.

Uplink latency is measured on the bench (B3). In the field, track command round trips (sent to result on the server) per hop depth.

**KPIs** (proposed targets, to confirm after the bench)

| KPI | Source | Target |
|---|---|---|
| Delivery per node | Routing tab delivery ratio (reboots are counted apart) | at least 99.5 % |
| Unplanned resets | "rebooted" state, reboot jumps | 0 |
| Silent or orphaned alarms outside drills | alarm list | 0 |
| Retries per message | Routing tab KPI | 1 or fewer on average |
| Router queue peak | Routing tab | 5 or fewer (alarm at 18) |
| Parent changes outside drills | inspector parent history | 2 or fewer per node per day |
| Command results, STRAN to every node daily | server | 100 % |
| Command round trip, always-on nodes, up to 3 hops | server | p95 of 10 s or less |
| Gateway reports | heartbeat every 60 s, topology every 300 s | no gaps outside drills |

**Failure drills** (days 2 to 6, one at a time, each marked in the site log)

| Drill | How | Pass |
|---|---|---|
| Router failure | power off a router with children for 30 min | children reroute within 5 min; their delivery ratio does not drop; the router rejoins within 3 min of power-on |
| Backhaul outage | Wi-Fi or GSM off for 1 h at a gateway with the flash chip | offline alarm raised; after reconnect every reading arrives, in order, none lost; `outbox_pending` returns to 0 and `outbox_dropped` stays 0 |
| Gateway failure (two gateways) | power off one gateway for 1 h | its routers move to the other gateway; the alarm is raised and then cleared |
| Site power cut | everything off for 1 min | whole tree back within 10 min; retries back to normal within 15 min |
| Broadcast command | one broadcast from the server | every node applies it once; all replies within 2 min |
| Sleeping sensor, dead parent | power off its parent while it sleeps | its next wake still reports, through another neighbour |
| Command to a node that is off | node off for longer than the command lifetime | the command expires and is not executed afterwards |

**Go / no-go:** every KPI met over the last 3 days, every drill passed, and no open alarm left unexplained.

## 10. Operation

**Routine checks**
* **Daily:** the alarm list.
* **Weekly:**
  * delivery ratio per node;
  * router children and queue peaks;
  * the trend of retries per message;
  * gateway `outbox_dropped`, which must be 0.
* **After any change of firmware or settings:** the `route_start` line and the tree on the Routing tab.

| State or alarm | What it means | First action |
|---|---|---|
| late | a report is overdue | wait one more period; check the node's parent on the map |
| silent | no frame for 3 periods (at least 30 min) | power, then radio: is its parent alive, did its neighbours lose it? |
| orphaned | the node hears no usable parent | its parent area: a router down, or a link that became marginal |
| rebooted | the node restarted in the last hour | repeated reboots point to power supply (a 1 W transmit needs several hundred mA) or the watchdog; read the reset counters |
| router overloaded | more than 20 children, or a queue near full | move sensors to another router, add a router, or lengthen the report periods |
| gateway offline | MQTT lost (Last Will) or 15 min without reports | backhaul and power; readings are kept in the flash outbox meanwhile |
| low battery | below 3.3 V | replace or recharge |

## 11. Troubleshooting

**A device never gets a parent (no `route_parent`)**
* Likely causes:
  * the module's air rate or channel differs;
  * the network ID differs;
  * the device is out of range;
  * its intended parent router has no parent itself.
* Check the module readback and the `network=` field of `route_start` on both devices.
* Fix: set the module (3.6), set the network ID, move the device or add a router, or fix the upstream device first.

**A sensor picks the gateway instead of the planned router**
* Cause: the gateway's rank 0 always wins when it is heard at all.
* On a bench this is expected: use the `ignore` filter (bench plan 1.1).
* On a site, the link to the gateway is marginal: change the placement (section 7, rule 5).

**A node flaps between parents and its retries rise**
* Cause: a marginal link to a low-rank neighbour.
* Check the inspector's parent history and retries.
* Fix the placement or the antenna.

**Delivery ratio is low after reboots**
* Cause: a device runs an image from before commit `3fef278`, which had the reboot miscount.
* Check the commit on the device label.
* Reflash every routed device.

**`route_drop reason=1` (queue full) at a router**
* Cause: overload, from report periods that are too short or too many children.
* Check the periods and the children count.
* Fix: periods of 10 min or more, another router or gateway (section 4).

**`route_drop reason=3` (no route) or `reason=4` (expired)**
* Cause: an orphaned subtree, a gateway down, or a message older than its 10-minute lifetime.
* Check the alarms and the map.
* Restore the parent or gateway; data held in queues is retried every 30 s while it is still alive.

**`route_drop reason=5` (loop)**
* This should never happen.
* Capture the consoles and send them to development.

**A command does not reach a sleeping sensor**
* Likely causes:
  * the command lifetime is shorter than the sleep;
  * the parent's queue is full (held commands share its 20 entries);
  * the parent changed.
* Check option 27 on the gateway and `route_mailbox` lines on the parent.
* Fix: raise option 27 above the sleep interval, and send fewer commands at once.

**A sensor never sleeps**
* Cause: the clock is not set; the log shows `sleep_deferred reason=RTC_UNTRUSTED`.
* Send STIME from the server.

**The gateway shows offline although it runs**
* Likely causes:
  * the broker refuses a client without a login (plain TCP, 3.7);
  * a Wi-Fi or GSM problem;
  * two gateways share one gateway ID.
* Check the gateway console for `gateway_presence online` lines and MQTT state lines, and look for repeated reconnects.
* Fix: enable TLS with credentials or allow the client on the broker; give each gateway a unique ID.

**The Routing tab stays empty for a site**
* Likely causes:
  * the gateway's company or region does not match the server account;
  * no routing message has arrived yet.
* Check the gateway's prefix on an MQTT client (`mosquitto_sub -v -t 'wiot/#'`).
* Set console options 2 and 3 on the gateway.

**Readings arrive late, in bursts**
* Cause: the gateway's backhaul was down and its outbox is draining.
* Check the heartbeat's `outbox_pending`.
* No action is needed if `outbox_dropped` stays 0.

**Repeated resets**
* Likely causes: the supply cannot deliver the 1 W transmit current, or the watchdog fires.
* Check the reset counters and the supply voltage during transmit.
* Fix: a stronger supply, then capture the console during a reset.

## 12. Limits of this release

* **No signal strength:** the E32/AS32 report no RSSI, so the parent choice uses rank only. Link-quality cost is a later phase (phase 6).
* **Security:**
  * All devices share one AES key, so a router could read what it relays.
  * Routing headers, beacons and ACKs are not authenticated.
  * Per-node keys and a hop tag are in phase 6.
* **Power profiles:** sleeping sensors use RTC_PERIODIC only. Wake-on-Radio sensors under routers are a later phase. Routers are always on.
* **Firmware:** the CubeIDE firmware has no routing yet, so a routed site runs the Arduino firmware on every device.
* **Mixed sites:** routed and legacy devices cannot work together on one channel. A site is either all routed or all legacy.
* **Gateway grants:** coordinated grants are off. Routing uses random access with jitter and backoff.
* **Large data:** large telemetry sent on a schedule overloads the channel, so large replies stay on request.
* **Airtime model:** the planning model is not measured yet; B1 measures it.
* **Server:**
  * no topology history (the replay draws the current tree);
  * no payload length in the gateway's "frame on air".
* **Network ID:** only its low byte is used.
* **Testing:** nothing has run on real radios yet (stage 1 is next).

## 13. Site build checklist

Before every field image and installation:

- [ ] Every device built from the same recorded commit, at `6b609eb` or later.
- [ ] `APP_LORA_ROUTING 1` and `APP_ROUTING_BENCH_TOOLS 0` on every image.
- [ ] Raw hex frame dumps off on site (`APP_DEBUG_RAW_FRAMES false`).
- [ ] Every module reads back `C0 00 00 1B 17 40`, or the site's agreed channel and power, and the value is recorded.
- [ ] TX power and channel within the national radio regulations.
- [ ] Unique addresses from 1 to 1022 across sensors, routers and gateways.
- [ ] The same network ID (low byte 1 to 254) on every device of the site.
- [ ] The same company and region on every gateway, matching the server account.
- [ ] Routers set to router on, with the NORMAL power profile and permanent power.
- [ ] Transmission period of 600 s on always-on sensors and routers, and sleep of 600 s on sleeping sensors.
- [ ] Gateway command lifetime longer than the longest sleep.
- [ ] Gateways with an S25FL064L: `APP_ENABLE_SPI_FLASH true`, and `gateway_outbox recovering capacity=8192` at boot.
- [ ] The broker accepts each gateway: plain TCP without login, or TLS with credentials.
- [ ] The same AES key on every device and the server.
- [ ] STIME sent to every sensor after installation.
- [ ] Commissioning sheet complete, and the tree on the Routing tab matches the site plan.
