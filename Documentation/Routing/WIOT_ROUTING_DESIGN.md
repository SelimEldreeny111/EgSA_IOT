# WIOT LoRa routing — design for the WIOT project

**Revision:** 0.3, 29 November 2026 · **Status:** approved by the project owner on 29 November 2026 (decisions D1–D13, section 13). Phase 1 (routing core, codec, simulator, ten flow scenarios, scale report, server codec) is implemented and tested; section 5.4 lists the rules the simulation added and section 6.3 the measured capacity.
**Project:** `IOT/Routing Project` (git branch `routing`). The original project stays unchanged at `IOT/IOT_STMCUBEIDE` (branch `main`).

---

## 0. Summary

The network becomes a tree of LoRa radios rooted at one or more gateways:

```text
            Server (MQTT broker, data service, command service, Routing tab)
                 ▲  MQTT over Wi-Fi/GSM (TLS optional)
       ┌─────────┴──────────┐
   Gateway G1            Gateway G2          rank 0, beacon, buffer to flash when MQTT is down
     │      │               │      │
  Router R1  Router R2 ┄┄┄┄┄┘   Router R3      rank 1, forwards + senses, beacon, RAM queue
   │   │        │                 │   │
  N1  N2    Router R4 (rank 2)    N3  N4      sensor nodes (leaves) pick one parent, never forward
            │   │   │
           N5  N6  N7
```

What changes, in one paragraph: a third firmware role, the **router** (a sensor node that also forwards), joins the sensor node and the gateway. The LoRa frame becomes the seniors' routed frame (14-byte header, 2-byte security header, payload, CRC-8). Gateways and routers send **beacons**; every node keeps a small **neighbour table**, picks the **parent** with the lowest path cost, and sends every message to that parent. Each hop is **acknowledged**; a lost ACK causes one retry, then the next neighbour. Routers learn **reverse paths** from uplinks so server commands can travel back down; a missing route triggers a **bounded flood**, and a command for a **sleeping** node waits in its parent's **mailbox** until the node's next uplink. The server gets a new **Routing** tab: a live map of gateways, routers and nodes, animated traffic, a node inspector with its routing table, and network health.

How latency stays low with many nodes (section 6): a non-blocking radio engine on routers and gateways, priority queues (ACK first, commands next), random jitter and backoff, per-fragment cut-through forwarding with no reassembly at routers, compact payloads, airtime budgets, and a published capacity model with a network simulator that measures delivery ratio and latency for 50–200 nodes before field work.

## 1. Sources and how they are used

| Source | What it provides | Use in this design |
|---|---|---|
| `WIOT Routing/Routing files/DDS-SF-14-00-24_WIOT Routing Protocol.docx` (seniors) | Roles, terminology, discovery, uplink/downlink rules, ACK/retry/buffering, frame tables, message types, routing table, MQTT topics | **The specification.** Every rule is implemented as written unless section 13 lists a decision. |
| `MoM-WIOT-15102026 (1).pdf` (seniors) | Phase 2 scope, architecture figure, **10-bit addresses**, path cost = parent cost + link cost, `topology` topic, milestones Nov 2026 / Dec 2026 / Mar 2027 | Address plan, cost model (link cost as a later step), topology topic, delivery plan. |
| `wiot-v5-flow.html`, mode **V5 + review fixes** | Ten scenarios step by step and suggested parameter values | Behaviour and acceptance tests. The earlier review records that on 5 Nov 2026 you approved the review fixes as requirements and allowed gateways to decrypt node traffic. |
| `WIOT Routing/design/routing-v5` (5 Nov review) and `WIOT Routing/WIOT/Phase2` (5–15 Nov implementation) | Open issues in the DDS, a full alternative implementation | Their findings are reused (ACK ambiguity, reboot counters, loops, sleeping children). Their wire profile is **not** reused: 48-byte frames with 21-byte bodies, CMAC on every hop, per-device AES-CCM keys, a PC companion for TLS and a new storage format would replace most of the tested system. |
| This project (Arduino firmware, STM32CubeIDE port, server v1.31) as of 27 Nov 2026 | Sensors, power modes, flash journal, watchdog, encrypted envelope, single-frame uplinks (240 B), gateway MQTT contract, serial console | **The baseline.** Routing is added to it; everything that works today keeps working. |

## 2. Roles

| | Sensor node (leaf) | Router | Gateway |
|---|---|---|---|
| Senses and reports | yes | yes ("forwards + senses") | no |
| Forwards other nodes' frames | no | yes | terminates them (bridges to MQTT) |
| Sends beacons | no | yes, once it has a parent | yes, rank 0 |
| Neighbour table / parent | yes / one parent | yes / one parent | no parent |
| Reverse paths (for commands) | no | for its descendants | for all its descendants |
| Radio | may sleep between reports | always listening | always listening |
| Power modes | NORMAL, RTC_PERIODIC (WOR later) | NORMAL only (mains or solar) | as today |
| Backhaul | – | – | ESP8266 Wi-Fi or SIM800, MQTT (TLS optional) |

Direct-MQTT nodes (SIM800 / Wi-Fi) are unchanged. They are not in the radio tree; the Routing tab shows them connected straight to the broker.

Build selection (both firmwares): `APP_ROLE` gains `APP_ROLE_LORA_ROUTER`. `APP_LORA_ROUTING 1` selects the routed frame (the Routing Project default). `0` keeps today's `EG` star network for comparison builds. The two wire formats never share a radio channel: a routed node cannot talk to a legacy gateway.

## 3. Frame format (routed frame, protocol version 5)

All multi-byte fields are big-endian. One radio frame is at most **240 bytes** (the size you validated for single-frame uplinks), so one frame carries up to **223 payload bytes**.

### 3.1 Primary header (14 bytes) — DDS Table 2

| Offset | Field | Size | Content |
|---:|---|---:|---|
| 0 | Type | 1 B | bits 7–4 protocol version (`5`), bits 3–0 message type (3.4) |
| 1 | Network ID | 1 B | deployed region / routing domain (1–254) |
| 2 | Source | 2 B | node transmitting this hop (10 bits used) |
| 4 | Destination | 2 B | next hop; `0x03FF` = broadcast |
| 6 | Origin | 2 B | node that created the message |
| 8 | Final destination | 2 B | target node for downlinks; `0x0000` = server sink for uplinks (DDS: "nodes place server as final destination") |
| 10 | Sequence number | 2 B | counter of the origin (separate counters for DATA-class messages and for beacons) |
| 12 | Hop count / flags | 1 B | bits 2–0 hop count: starts at N, decremented once per forwarding; bit 3 `FRAG` (fragment header present); bit 4 `FLOOD` (bounded flood copy); bits 7–5 reserved, 0 |
| 13 | Length | 1 B | payload bytes in this frame (after the security header) |

### 3.2 Security header (2 bytes, +4 when tagged) — DDS Table 3

| Field | Size | Content |
|---|---:|---|
| Version | 1 B | security suite: `1` = today's envelope `[0x01][IV 16][AES-128-CBC(PKCS#7(protobuf))]` |
| Flags | 1 B | `0x00` plain, bit 0 encrypted, bit 1 authenticated (tag present) |
| Security tag | 4 B, optional | only when bit 1 is set (section 7) |

### 3.3 Payload and trailer

* Payload: `Length` bytes. Routers never parse it (they forward the bytes unchanged), so a router cannot read sensor messages or commands it relays.
* Trailer: **CRC-8** (1 byte), polynomial `0x07`, init `0x00`, no reflection, covering **header + security header + payload** (decision D2).
* Fragment header (only with `FRAG`): first 2 payload bytes = fragment index, fragment count. A message larger than 223 bytes (full telemetry up to 481 B, history replies up to 577 B) is split into up to 3 frames (221 data bytes each) with the same Origin and Sequence. **Each fragment is routed as an independent frame** with its own hop ACK; only the final destination reassembles. Routers need no reassembly buffers, and a lost fragment is resent alone.

Frame sizes: overhead 17 bytes. Status (65-byte envelope) = 82 B, ACK = 18–19 B, beacon = 28 B, full frame = 240 B.

### 3.4 Message types — DDS "Message Type" table

| Code | Type | Direction | Payload |
|---:|---|---|---|
| 1 | DATA | up | encrypted Telemetry (sensor readings, history) |
| 2 | CMD | down | 2-byte remaining lifetime (s), then the encrypted `CMD_Message` (command ID = `request_id`) |
| 3 | CMD_RESULT | up | encrypted Telemetry with `command_ack_*` (today's command reply) |
| 4 | BEACON | – | plain: gateway ID 2 B, rank 1 B, parent ID 2 B, flags 1 B (time valid, accepting children), UTC 4 B when the gateway has trusted time, children count 1 B |
| 5 | STATUS | up | encrypted Status (battery, valve, power) plus routing health: parent, rank, neighbour count, queue use, drops |
| 6 | ACK | hop | 1 B status (0 accepted, 1 duplicate, 2 queue full, 3 no route); +1 B fragment index for fragments |
| 7, 8 | JOIN_REQ / JOIN_ACK | – | reserved (DDS: not implemented) |
| 9 | WAKE | down, last hop | WOR wake probe for sleeping leaves (later phase) |

ACK frame (DDS ACK table): Source = acknowledging node, Destination = the hop that sent the frame, Origin and Sequence copied from the acknowledged frame, Final destination = the hop that sent it, hop count 0. The DDS gives the ACK "the same message type"; this design gives it its own code so a receiver never mistakes an ACK for a message (decision D1).

Mapping from today's frame types: StatusTelemetry → STATUS, SystemTelemetry → DATA, command reply → CMD_RESULT, Command → CMD, BroadcastCommand → CMD to `0x03FF`, WakeProbe → WAKE. `UplinkGrant` and the `EG` fragment frames have no routed equivalent (section 5.9).

## 4. Addresses and identities

* 10-bit addresses (MoM): `0x001`–`0x3FE` for nodes, routers **and gateways**, unique per network ID. `0x000` = server sink, `0x3FF` = broadcast. Today's gateway address 0 and node IDs above 1022 must change (decision D4). Suggested convention: gateways 1000–1022.
* Network ID: 1 byte per site/region, replacing today's 2-byte `0x4547` (decision D5).
* A message is identified by **(network, origin, sequence, type, fragment index)**. The immediate source changes every hop; origin and sequence never change, including on retry or when another neighbour is tried (DDS: "always preserve the original message and origin sequence number end-to-end").
* Sequence counters survive reboots: the next value is reserved in blocks of 100 in the EEPROM image before use (review fix, flow scenario 9). After a reset, the node jumps to the next block, so neighbours never discard its beacons or data as old. DATA and beacon counters are separate (DDS).
  * The jump skips one whole block past the reservation (30 Nov 2026): the last value used before the reset can be just below the reserved end, so continuing at the end could look like a gap of 1–100. With the skip a reboot is always 101–200 ahead, which the server counts as a reboot jump (gaps of 100 or less are lost messages, 8 and 10.3). Found while writing the bench plan: before the fix one router and one leaf reboot made the Routing tab show 28 % delivery for 100 % delivered. A Standby wake of a sleeping node (5.6) continues its counter and does not jump.
* Commands keep today's `request_id` as the unique command ID. A retried or re-routed command keeps it, and the node's existing replay cache prevents a second execution.

## 5. Routing behaviour

Each rule below cites the DDS paragraph it implements or the flow fix it adds.

### 5.1 Discovery (flow scenario 1)

* A gateway broadcasts a beacon every **B = 90 s ± 10 %** with rank 0 and its own beacon sequence.
* A router that has a parent broadcasts its own beacon with its rank (parent rank + 1), its parent ID and its own sequence. A router without a parent does not beacon (it withdraws).
* Leaves never beacon; they pick a parent among routers and gateways.
* The first beacon after power-on is delayed by a random 0–B, so a whole site powering up together does not collide (flow scenario 10 fix).

### 5.2 Neighbour table (DDS Table 5, MoM table)

| Field | Content |
|---|---|
| Neighbour ID | router or gateway address |
| Gateway ID | the root it leads to |
| Hop count (rank) | advertised rank |
| Parent ID | the neighbour's own parent (loop check, flow scenario 6 fix) |
| Seq. No. | last beacon sequence |
| Last beacon | receive time |
| Receive history | last 4 expected beacons (bitmap) |
| Transaction failures | consecutive failed forwards |
| Status | Active / Inactive / Provisional |
| Expiry | when the entry is considered stale |
| RSSI / quality | not available on the E32-TTL-100 (DDS: not implemented) |

Rules: up to **x = 6** entries (DDS "x candidates"). A beacon whose sequence did not increase for the same source is discarded (DDS), except after a reboot jump (5.1). **K = 3** missed beacons or 3 consecutive failed transactions → Inactive (DDS). An inactive neighbour becomes usable again only after **3 of the last 4** beacons arrive (flow scenario 4 fix), so a flapping link is not chosen again immediately.

### 5.3 Parent selection

* Cost = advertised rank + 1 (DDS: "current implementation will take into consideration parent cost only"). The MoM's link cost (loss rate from beacon gaps) is a later phase; the receive history already provides it.
* Choose the lowest cost; keep the current parent on ties; switch to a better parent only after it is better for 2 beacons (no flapping).
* Never choose: a neighbour whose parent is this node (flow scenario 6 fix), or a neighbour of higher rank than this router's own rank while it still has a parent (DDS loop protection). When the parent is lost, the router withdraws its rank first, then accepts a longer path.

### 5.4 Uplink forwarding (flow scenarios 2–5)

1. The origin builds the frame: Final destination = server sink, hop count = **N = 6**, its next sequence number.
2. Every hop answers with an ACK as soon as the frame is admitted to its queue. A router that cannot store the frame answers "queue full" so the sender moves on at once.
3. No ACK within **A** (about 600 ms after the frame left the radio, to be measured): send again **once** with the same sequence, then try the next active neighbour (DDS). A message is attempted at most 2 times per neighbour, and given up when its lifetime (default 10 min) ends.
4. Three consecutive failed transactions make that neighbour inactive (DDS).
5. A router that receives the same (origin, sequence, fragment) again drops it but ACKs again (DDS). The duplicate cache keeps 128 entries for 10 minutes.
6. Each forwarding decrements the hop count once; a frame arriving with hop count 0 is dropped unless this node is its final destination (DDS).
7. A router buffers up to **n = 20** frames in RAM while it has no parent and drains them when a route returns (DDS).

**Refinements found in simulation (phase 1).** The DDS rules alone collapsed under load or lost messages. These rules, all implemented and tested, close the gaps:

| Rule | Problem it solves |
|---|---|
| **Stop-and-wait:** after a unicast frame, a node stays silent until the ACK arrives or the ACK's airtime + 150 ms has passed. | A half-duplex radio that sends its next frame at once misses the ACK coming back; congestion then looks like broken links. |
| **A fresh beacon resets a neighbour's failure count, and any frame heard from it keeps it alive.** | Collisions in a busy channel were mistaken for dead neighbours; noisy links still lose their beacons and are still dropped (flow scenario 4). |
| **A node with no other candidate never declares its only parent dead from failed sends;** missed beacons still do. | Declaring it dead only silences the node for minutes. |
| **Tries window:** at most 8 transmissions per message. Buffering without limit (only the lifetime) applies only while the node has no route at all. A new parent gives every waiting message at least two fresh tries. | Endless retries re-hammered a congested channel; messages that spent their tries on a dead parent were lost. |
| **Binary exponential random backoff** (0.25–2.5 s, doubling per transmission) for retries and for "queue full" answers. | Hidden senders kept colliding in lock-step (flow scenario 10, "retries back off at random"). |
| **Local repair:** after losing its parent, a node may move at once to any neighbour ranked better than its old rank, without withdrawing. Neighbours ranked equal or worse are trusted only from beacons heard after the loss. | Withdrawal cascades cut whole subtrees off for minutes, and stale ranks caused count-to-infinity loops. |
| **"Accepting" beacon flag** only breaks ties between equal ranks. | Used as a cost it flipped with queue load and made children flap between parents. |
| **Flood copies:** each router repeats a flood 3 times within a 6 s window. | Two routers that cannot hear each other collided at the next hop on every single copy (flow scenario 8). |
| **A parent that is still heard is congested, not dead** (phase 3): with no better-ranked replacement, failed hops make the parent inactive only after 100 s without any frame from it (`parentSilenceMs`, just over one beacon interval: a parent that silent has missed a beacon). | A broadcast answered by every node made a router drop its gateway after three collided hops; with no usable alternative it withdrew and orphaned its subtree for the ~4.5 min a recovery takes. 15 s proved too short: a busy parent can stay silent that long. A dead parent is still dropped after ~100 s, faster than three missed beacons (~270 s). A better-ranked alternative is still taken after three failures, as before (flow scenario 4). Messages behind such a suspect parent wait as an orphan's would, instead of spending their 8 tries on it (otherwise a reading was lost during a gateway failure, scenario 6). |
| **A leaf adopts the neighbour that carried its message** when its parent had just failed (phase 3, scenario 12). | Failure counts do not survive Standby, so a sleeping node would otherwise retry a dead stored parent on every wake before using the alternate. A leaf has no children, so this cannot form a loop. |
| **Replies to a broadcast are spread** over 30 s (`broadcastReplySpreadMs`); other uplinks keep the 0–1 s origin jitter. | Every node of a tree answered a flood in the same second: 100+ collisions and replies late by minutes (scenario 11). With both rules no reply is lost and most arrive within 90 s (all within 3 min in the worst seeds); collisions fall by about two thirds. |

### 5.5 Reverse paths and commands (flow scenarios 7–8)

* Every router and gateway records **origin → previous hop** from each accepted uplink, with an expiry of 3 report periods of that origin. The origin's report period travels in its STATUS. Old buffered uplinks do not overwrite a fresher route.
* The server sends a command to the gateway that last heard the node. The gateway sends it to the next hop from its reverse table; each router does the same.
  * As built (phase 3): the server's routing view picks, in order, the gateway that delivered the node's latest frame within 3 report periods, an online gateway holding a live reverse route, the gateway named in the node's STATUS, any online gateway (it floods a bounded copy), then the last known one. A node the routing view does not know (a direct-MQTT node) keeps `<prefix>/<node>/cmd`.
  * A broadcast goes to the regional topic (direct-MQTT nodes) and to every gateway's `broadcast` topic; each gateway floods its own tree once. A node reached by two gateways gets two copies with the same request ID and its replay cache executes it once.
* No route, or a stale route at a router: a **bounded flood** (flow scenario 8 fix). The frame goes to broadcast with `FLOOD` set; each router relays a given flood once (3 copies at random moments within 6 s, see 5.4). The node named in Final destination acts on it, nobody else. Hop count and the duplicate cache bound the flood.
* Every CMD carries a **remaining lifetime** (2 bytes, seconds). Each router subtracts the time it held the frame and drops expired commands (DDS "expiry count").
* The node checks the command ID in its replay cache, executes once, and answers with CMD_RESULT (accepted / rejected / executed / failed). The result climbs the tree like any uplink.

### 5.6 Sleeping nodes — mailbox at the parent (flow scenario 8 fix)

> **Status (30 November 2026): built in the Arduino firmware.** A routed sensor node may run RTC_PERIODIC (controller and LoRa POWER_DOWN); routers stay NORMAL. Across each Standby reset the node keeps one 32-bit **warm word** in RTC backup register DR18: parent (10 bits), parent rank (3 bits, 7 = none), the low 7 bits of its sequence counter and a CRC-12 (every single-bit and every burst error up to 12 bits is rejected). DR18 was freed by deriving the power manager's sleep duration from deadline − request (its checksum still covers it, so sleep records of older firmware stay valid). On a scheduled Standby wake the node adopts the stored parent at once (no beacon wait) and continues its counter inside the persisted reservation block, so a wake writes no EEPROM; the word is cleared once used, so a crash reset starts cold. The node sleeps only when its queue is empty, no ACK is owed, nothing is being received and the 2 s receive window after its ACKed report has closed. Its messages live 3 beacon intervals, which bounds the awake time when no route exists. A dead stored parent is replaced through the failure rules, and a leaf adopts the neighbour that carried its message when its parent failed (5.4). Commands for sleeping nodes need `APP_ROUTING_COMMAND_LIFETIME_SECONDS` longer than the sleep: the default is now 30 min. Simulator scenario 12: 30 wakes report through the stored parent within 15 s with no EEPROM write and no sequence gap; a command sent while the node sleeps arrives after its next wake; a dead stored parent is replaced.

A leaf that sleeps (RTC_PERIODIC) declares it in its STATUS. Its parent then keeps a command for it in a **mailbox** instead of retrying a radio that is off. As built, the mailbox is not a separate table: a held command stays in the parent's relay queue (20 entries on a router, 8 on a gateway), marked as held for that child. Right after the leaf's next uplink, the parent ACKs it and immediately sends the waiting command. The leaf keeps its receiver on for a short window after each uplink (start with 2 s, to be measured). The command's lifetime keeps counting while it waits.

### 5.7 Gateways

* ACK a frame only after it is stored. Then publish asynchronously, never while a router is waiting for an ACK.
* Today's outbox logic (uplinks held until the server receipt, republish, expiry) stays. When MQTT is down, uplinks also go to a **flash outbox** partition on the S25FL064L (DDS: "gateways buffer to flash").
  * As built (30 Nov 2026, `src/storage/UplinkOutbox.*`, routed gateways with `APP_ENABLE_SPI_FLASH`): a ring of 1 KiB slots over the whole 8 MiB chip (8192 uplinks); each record has a 20-byte header and up to 640 payload bytes under a CRC-32; pages are programmed payload first and the header last, so a power cut never leaves a half record; publishing clears one header byte (no erase); a sector is erased only when the writer enters it, and unpublished records it still holds are dropped and counted. Recovery after a reset scans 32 slot headers per loop pass. While MQTT is down the gateway moves each received uplink to flash, so nodes keep getting ACKs instead of QUEUE_FULL; after reconnect the backlog is published oldest first, one per loop pass after fresh uplinks, on the same node topics. The heartbeat reports `outbox_pending` and `outbox_dropped`. Without the chip the gateway logs it and keeps the RAM behaviour. Host test: 56 checks, including a power cut at each of 30 write steps.
* Reassemble fragments by (origin, sequence), then publish the complete envelope on the node's topic exactly as today, so the server's data path and history download do not change.
* Publish the routing view: a topology record (neighbours, children and their parents) every 5 minutes and on change, plus a compact **traffic** record batch every few seconds (origin, sequence, type, hops used, previous hop, ACK/retry outcome). These feed the server's Routing tab.
  * Encoding (phase 2): protobuf messages `Gateway_Topology` and `Gateway_Traffic` in `sensor.proto`, inside the usual AES envelope, like the heartbeat. A topology snapshot is split into pages (page 0: gateway health, neighbours and 8 routes; later pages: 22 routes each), so every page fits one 640-byte envelope in the worst case; a 41-route tree measured 3 pages of about 240 bytes. A traffic batch holds up to 24 records, as many as fit one envelope (worst case 609 bytes).
  * Order of work in the gateway loop: node uplinks first, then traffic (every 2 s while frames move, at once at 12 records), then topology (every `APP_ROUTING_TOPOLOGY_SECONDS`, and within 30 s of a neighbour or route change, one page per pass), then the heartbeat.
  * Each sensor node and router adds `Routing_Node` (role, parent, rank, gateway, neighbours, children, queue peak, retries, failures, drops, parent changes) to every STATUS as field 41: the server draws the whole tree from these, while the gateway alone only knows its own neighbours and next hops.
* The eight-slot reply table no longer stalls the tree: when it is full, a reply the broker already has gives its slot to a newly arrived uplink (the v1.31 server sends no receipts). While MQTT is down nothing is reclaimed, uplinks wait in the radio queue, and the routing core answers QUEUE_FULL so senders back off.
* Several gateways can hear the same frame; the server removes the duplicate (same envelope bytes, section 8).

### 5.8 End-to-end checks

Sequence gaps per origin show the server what was lost (DDS). Readings keep the node's own timestamp, so late data is placed correctly. The server separates "lost", "late", "after reboot jump" and "not sent" gaps instead of counting every gap as a loss.

### 5.9 Existing features in routing mode

| Today | Routing mode |
|---|---|
| Coordinated grants (`UplinkGrant`, gateway roster) | Off. A gateway cannot schedule nodes two hops away, so the seniors' random access with jitter and backoff replaces it (decision D7). Parent-local scheduling is a later option if measurements need it. |
| Single-frame uplink (240 B) | Kept: the routed frame is 240 B at most. |
| `EG` 48-byte fragments with per-fragment ACK | Replaced by routed fragments (3.3). |
| Gateway re-ACK of delivered uplinks | Becomes the general duplicate rule on every hop (5.4). |
| WOR power mode on leaves, WOR TX on the gateway | Later phase: routers must then send the wake probe to WOR children. The first routing release supports NORMAL and RTC_PERIODIC leaves (decision D9). |
| Gateway receipts, delivery events, heartbeat | Kept; the heartbeat adds routing health and becomes retained with a Last Will "offline" (DDS Table 6). |
| Serial configuration console | Gains role, network ID and routing parameters. Built 30 Nov 2026: options 24–28 (router role, hop limit, beacon interval; on gateways command lifetime and topology interval), settings record version 2 (a version-1 record still loads with routing defaults), a router must run NORMAL power, WOR transmit is hidden on routed gateways. |

## 6. Latency and capacity with many nodes

The radio is the bottleneck: at the 2.4 kbps air rate every byte takes about 3.4 ms of airtime, and every hop transmits the frame again. The design therefore attacks both airtime and waiting.

### 6.1 Engine design

* **Non-blocking radio engine** on routers and gateways. Today `sendLoraFrame()` waits for the ACK in a loop; a router doing that would miss frames from its children. The new engine is a state machine (queued → backoff → sending → waiting for ACK → done / retry / alternate); receiving continues during every wait.
* **The radio keeps running during every other wait** (phase 2). Routed builds implement Arduino's `yield()` hook: `delay()`, the RS485 sensor waits, PubSubClient and TinyGSM (`TINY_GSM_YIELD`) all call it, and it runs one engine pass per millisecond (UART bytes, ACKs, forwarding, timers) behind a re-entry guard. A gateway therefore acknowledges hops while an MQTT publish or a modem reconnect is in progress, and a router keeps forwarding while it reads its own sensors.
* **Priority queue:** ACK (sent immediately, no jitter) > CMD and CMD_RESULT > forwarded STATUS/DATA > own reports > beacons (on schedule).
* **Collision avoidance without coordination:**
  * random jitter on beacons (±10 %), on reports (0–1 s), on forwards (20–300 ms) and on retries (random exponential backoff);
  * listen-before-talk: a router does not start sending while bytes are arriving on its radio UART.
* **Cut-through fragments:** routers forward each fragment as soon as it arrives; no per-hop reassembly delay or buffer.
* **Airtime budget:** a router caps its own transmit share and drops the oldest routine data first when overloaded, never commands or results. STATUS reports drops, so overload is visible.
* **Compact reports:** routed nodes send the short Status (82 B on air) by default. The full Telemetry (up to 3 frames) goes out on request or at a slower rate.

### 6.2 Planning model (to be replaced by bench measurements)

Assumptions: frame airtime ≈ 0.1 s + 3.4 ms × bytes, so Status 0.38 s, ACK 0.16 s, beacon 0.2 s, full frame 0.92 s. One hop of a Status report ≈ 0.6 s of channel time including the ACK and the turnaround.

Channel use in one radio area where all devices hear each other (worst case):

```text
U = N × d × 0.6 s / P   +   (routers + gateways) × 0.2 s / 90 s
N = nodes, d = average hops, P = report period
Keep U ≤ 0.25: above that, collisions and retries grow quickly.
```

| Nodes N | Avg hops d | Report period P | U | Verdict |
|---:|---:|---:|---:|---|
| 30 | 2 | 5 min | 0.13 | comfortable |
| 100 | 3 | 5 min | 0.62 | overloaded: use P ≥ 15 min or more gateways |
| 100 | 2 (2 gateways) | 10 min | 0.22 | OK (0.11 per area if the two areas do not hear each other) |
| 200 | 3 | 15 min | 0.44 | split into 2 radio areas (gateways on separate channels) |
| 30 | 2 | 15 s (today's default) | 2.4 | impossible: routed nodes need minutes, not seconds |

Latency without contention: about 0.7 s per hop. 3 hops plus the gateway publish ≈ 2.5 s to the server. Each retry adds about 1.7 s. A command to a sleeping leaf waits for its next report.

**Scaling levers**, in order:
1. Longer report periods for routed nodes.
2. More gateways: fewer hops, and smaller radio areas.
3. Separate radio channels per gateway area.
4. Compact payloads.
5. Parent-local scheduling, if the simulator shows it is needed.

The deployment size you target (decision D13) decides which levers the first release needs.

### 6.3 Simulation results (phase 1, 29 November 2026)

The host **network simulator** (`Node/IoT_Node_Encrypted/tests/routing`) runs the real routing core on a shared channel with:
* the airtime model of 6.2;
* half duplex;
* collisions, including routers that cannot hear each other;
* listen-before-talk that only sees a frame after 200 ms (the E32 outputs bytes late);
* link loss that grows towards the edge of range.

Random topologies: the gateway in the middle, the router tree grown outward, sensors anywhere a router can hear. Every node sends Status (65 B) and one typical telemetry (177 B) per hour. Each figure is the **worst of 3 topologies**, over 2 simulated hours after 10 minutes of tree formation.

| Network | Status delivered | Telemetry delivered | Latency p50 / p95 | Retries per message |
|---|---:|---:|---|---:|
| Bench demo: 1 GW, 1 router, 3 sensors, 1-min reports | 100 % | – | 1.2 / 9.0 s | 0.38 |
| **Pilot (D13):** 1 GW, 8 routers, 50 sensors, 3 hops, 10 min, 2.4 kbps | **99.9 %** | **100 %** | **1.7 / 10.9 s** | 0.68 |
| Pilot, every telemetry at its largest size (3 frames) | 65 % | 38 % | 3.1 / 201 s | 3.3 |
| Design limit (D13): 1 GW, 15 routers, 100 sensors, 4 hops, 15 min, 2.4 kbps | 70 % (one topology collapses) | 69 % | 3.2 / 247 s | 5.0 |
| Design limit, 15 min, **4.8 kbps** air rate | **100 %** | **100 %** | **1.4 / 8.0 s** | 0.57 |
| Design limit, **30-min** reports, 2.4 kbps | **100 %** | **100 %** | **2.4 / 12.1 s** | 0.78 |
| Two gateways, 200 sensors, 30 routers, 15 min, 2.4 kbps (one shared channel) | 99.5 % | 99.1 % | 3.2 / 41.7 s | 1.3 |
| Overload: pilot with 1-min reports | 1.3 % | – | collapses | 5.6 |

What this means:
* The pilot works at today's 2.4 kbps air rate with margin.
* The D13 design limit (100 sensors per gateway at 15 minutes) does not hold at 2.4 kbps: past a load threshold, random access collapses (retries feed on themselves). It needs either **4.8 kbps** air rate or **30-minute** reports. **Decision (29 Nov 2026): 4.8 kbps** for routing deployments; routing keeps hops short, and the bench confirms the hop range.
* Hourly telemetry at the largest size (481 B, history/flash detail) overloads even the pilot. Large replies stay on request.
* The latency figures are simulated with the planning airtime model. They are confirmed or corrected on the bench (phase 2), and the scale report is re-run with the measured airtime.

Re-run with `tests/routing/run_tests.ps1 -Scale` (about 15 minutes) or `-QuickScale`.

**Re-run after phase 3 (29 November 2026).** The two phase 3 rules of 5.4 (a parent that is still heard is congested, not dead; messages behind a suspect parent wait instead of spending their tries) remove the collapse: it was a cascade in which routers dropped their working parent after collided hops and orphaned their subtrees.

| Network | Status delivered | Telemetry delivered | Latency p50 / p95 | Retries per message | Channel use |
|---|---:|---:|---|---:|---:|
| Pilot (D13), 2.4 kbps | 100 % | 100 % | 1.7 / 10.6 s | 0.68 | 18 % |
| Pilot, every telemetry at its largest size | 99.9 % | 88.8 % | 2.2 / 33.9 s | 1.35 | 31 % |
| Design limit (D13), 15 min, 2.4 kbps | **99.9 %** (was 70 %) | **99.6 %** (was 69 %) | 3.0 / 35.1 s | 1.19 (was 5.0) | 37 % |
| Design limit, 15 min, **4.8 kbps** | 100 % | 100 % | 1.4 / 8.0 s | 0.57 | 14 % |
| Design limit, 30-min reports, 2.4 kbps | 100 % | 100 % | 2.2 / 11.9 s | 0.80 | 22 % |
| Two gateways, 200 sensors, 2.4 kbps | 99.5 % | 99.8 % | 2.9 / 23.4 s | 1.18 | 38 % |
| Overload: pilot with 1-min reports | 2.8 % | – | collapses | 8.7 | 528 % |

The design limit now also holds at 2.4 kbps, but with a third of the channel busy and a p95 latency of 35 s; at 4.8 kbps it uses 14 % and p95 is 8 s. The 4.8 kbps decision (D13) keeps that margin for bench airtimes worse than the planning model. Large telemetry on a schedule still loses about one in nine at the pilot size: large replies stay on request.

## 7. Security

* The node ↔ server envelope (AES-128-CBC, random IV) is unchanged and end-to-end. Routers forward it without decrypting. The gateway may decrypt (your 5 Nov decision), as it does today to check command targets.
* Today all devices share one AES key, so a router could technically decrypt what it relays. The DDS says routers "cannot read". Making that true needs per-node keys, derived from a site master key and the node ID: the server and gateways hold the master, each node holds only its own key. Proposed as a later phase (decision D8).
* The routing header, beacons and ACKs are plain, as in the DDS. A forged beacon or ACK could misroute traffic. The optional 4-byte tag (a truncated AES-CMAC under a site routing key) closes that gap; it is proposed for the same later phase.

## 8. MQTT contract

`<prefix>` = `wiot/<company>/<region>` (today's site prefix). The DDS `{site}` maps to it. Gateway-scoped topics live under `gateway/<gw>`, so a gateway ID can never be confused with a node ID in the topic shape.

| Topic | Publisher | Purpose | Status |
|---|---|---|---|
| `<prefix>/<node>/status` | gateway (or direct node) | node STATUS envelope | today |
| `<prefix>/<node>/data` | gateway (or direct node) | node DATA envelope | today |
| `<prefix>/<node>/cmd_result` | gateway | CMD_RESULT envelope (DDS Table 6) | built 30 Nov 2026; the server reads it like `/data`, where legacy gateways keep publishing replies |
| `<prefix>/gateway/<gw>/cmd/<node>` | server | command for one node through that gateway (DDS `{gw}/{node}/cmd`) | built (phase 3); a routed gateway subscribes `cmd/+` for its own ID only and no longer `<prefix>/+/cmd`, so two gateways never both transmit one command; node 1..1022 |
| `<prefix>/gateway/<gw>/broadcast` | server | command for every node under one gateway | built (phase 3) |
| `<prefix>/gateway/<gw>/status` | gateway | heartbeat, retained, with the routing engine's health and the flash outbox counts | built 30 Nov 2026 |
| `<prefix>/gateway/<gw>/presence` | gateway / broker | plain text: "online" (retained, after each connection) and the retained Last Will "offline" | built 30 Nov 2026; plain text because a PubSubClient will is a C string, so it cannot carry the encrypted heartbeat; the server marks the gateway offline at once |
| `<prefix>/gateway/<gw>/topology` | gateway | neighbour/children/parent table (MoM) | new |
| `<prefix>/gateway/<gw>/traffic` | gateway | batched per-frame records for the Routing tab | new |
| `<prefix>/gateway/<gw>/event`, `<prefix>/<node>/receipt` | gateway / server | delivery events and server receipts | today |

Direct-MQTT nodes keep `<prefix>/<node>/cmd` and `<prefix>/broadcast`.

Server de-duplication: the same uplink heard by two gateways has identical envelope bytes (same IV), so the server stores it once (fingerprint within a time window) and records both gateways as observations.

## 9. Firmware architecture

```text
            ┌────────────── shared, portable C++14 (no Arduino / HAL) ──────────────┐
            │ RoutingCore: FrameCodec · NeighbourTable · ParentSelector ·          │
            │ ReverseRoutes · DuplicateCache · RelayQueue · Mailbox · FloodControl │
            │ · CounterAllocator · RoutingEngine (state machine) · Stats           │
            └───────────────▲─────────────────────────────▲───────────────────────┘
        adapters: RadioPort (UART, AUX, TX done), Clock, Storage (EEPROM image), Random
      ┌─────────────────────┴───────────┐        ┌──────────┴─────────────────────┐
      │ Arduino firmware                 │        │ STM32CubeIDE port              │
      │ Node/IoT_Node_Encrypted          │        │ WIOT_STM32CubeIDE              │
      │ (copied by the sync tool)        │        │ (gen_routing.py, verbatim)     │
      └──────────────────────────────────┘        └────────────────────────────────┘
            ▲ same code also runs in the host network simulator and the co-simulation
```

* One routing core, written once and tested once, is used by both firmwares, the simulator and the co-simulation. The sync tool copies it into the CubeIDE port unchanged, as it already does for the power manager and the journal.
* Fixed memory pools, no heap. Every table has a size, an eviction rule and a counter in STATUS.
* Application changes:
  * `Application` (leaf and router reporting, mailbox window, roles);
  * `GatewayApp` (reverse routes, gateway-scoped topics, topology and traffic publishing, flash outbox);
  * `LoraLink` (new framing, non-blocking engine; the legacy path stays behind `APP_LORA_ROUTING 0`);
  * `AppConfig` and the serial console (role, network ID, parameters).

Memory for the CubeIDE port. The routing core itself was measured on arm-none-eabi (-Os, phase 1): 11.1–11.7 KB of code; engine RAM 3.4 KB (leaf), 9.7 KB (router), 13.0 KB (gateway). The role totals are confirmed with the real ELF files in phase 2.

| Role | Today (flash / static RAM) | Routing adds (RAM) | Expected |
|---|---|---|---|
| Leaf | 95.1 KB / 36.9 KB | 3.4 KB engine, 11 KB code | fits |
| Router | – (leaf build + routing) | 9.7 KB engine (20-frame queue, 64 reverse routes, 128-entry duplicate cache), 11.4 KB code | ~47 KB RAM; flash ~110 KB of the 128 KB limit (tight, watch closely) |
| Gateway | 63.1 KB / 48.4 KB | 13.0 KB engine (128 reverse routes, 4 reassembly slots), 11.7 KB code; today's 16 held uplinks (~10 KB) become the outbox | about 55–60 KB of 64 KB RAM: the tightest; buffers sized from measurements |

Measured on the Arduino firmware (phase 2, 29 November 2026; BLACKPILL_F401CC, example configuration, NORMAL power, no warnings):

| Arduino build | Flash | Static RAM | Notes |
|---|---|---|---|
| Sensor node, routed | 123.4 KB (47 %) | 37.9 KB (57 %) | the legacy `EG` link is compiled out |
| Router | 123.4 KB (47 %) | 37.9 KB (57 %) | same image size as the sensor node: one engine size for every role |
| Gateway, ESP8266, routed | 84.4 KB (32 %) | 56.6 KB (86 %) | engine 13.0 KB, inbound 2.6 KB, traffic ring 0.8 KB; 9.0 KB left for stack |
| Gateway, SIM800, routed | 86.8 KB (33 %) | 53.7 KB (81 %) | |
| Gateway, ESP8266, legacy (`APP_LORA_ROUTING 0`) | 77.9 KB (30 %) | 48.6 KB (74 %) | reference |

After the Arduino routing features were completed (30 November 2026; per-role pools in `config/RoutingPools.h`, gateway queue 8):

| Arduino build | Flash | Static RAM | Left for stack |
|---|---|---|---|
| Sensor node or router, routed | 125.6 KB (47 %) | 37.9 KB (57 %) | 27.6 KB |
| Sleeping sensor node (RTC_PERIODIC) | 125.5 KB (47 %) | 37.9 KB (57 %) | 27.6 KB |
| Gateway, ESP8266 | 87.1 KB (33 %) | 53.2 KB (81 %) | 12.3 KB |
| Gateway, ESP8266, flash outbox | 92.3 KB (35 %) | 54.3 KB (82 %) | 11.2 KB |
| Gateway, SIM800 | 89.5 KB (34 %) | 50.4 KB (76 %) | 15.2 KB |

The 8 KB `eeprom_buffer` of the STM32duino EEPROM emulation was already in every build. All roles use the gateway-sized pools today. Per-role pool sizes (a leaf needs about 3.4 KB) would give the gateway back RAM only if it shrinks its own queue (20 entries, 5.5 KB; a gateway only queues commands): this is the first lever if the gateway's stack margin becomes tight.

## 10. Server — the Routing tab

### 10.1 Data

New SQLite tables:
* `rt_device`: id, role, gateway, parent, rank, last seen, battery, report period, firmware.
* `rt_link`: child, parent or neighbour, kind (parent / backup / heard), first and last seen.
* `rt_traffic`: time, gateway, origin, sequence, type, hops, previous hop, outcome.
* `rt_alarm`.

Inputs: the `topology` and `traffic` topics, STATUS routing fields, gateway heartbeats and the Last Will. The node data and command paths are the existing ones; commands now go to the gateway that last heard the node (fresh within 3 report periods), with a fallback to another gateway.

### 10.2 Screen (modelled on the seniors' flow page)

* **Live map:**
  * gateways at the top, routers by rank, leaves below;
  * parent links solid, backup and heard neighbours dashed;
  * node colour by state (OK, late, silent, orphaned, rebooted);
  * badges for battery and children count.
* **Traffic animation:** each frame moves along its path, coloured as in the flow page (DATA orange, ACK green, CMD and result purple, beacon blue, MQTT light blue), with lost and discarded markers. Live updates arrive over the server's existing Socket.IO channel.
* **Inspector:**
  * the selected node's routing table, parent history, sequence gaps (loss %), hop count and last latency;
  * the last frame decoded field by field with byte sizes, like the flow's "Frame on air".
* **Timeline:** replays the last hour.
* **Health KPIs:** nodes online, average hops, delivery ratio, retries, router queue peaks.
* **Alarms (DDS monitoring):** silent node, orphaned node, low battery, router with too many children, gateway offline.

Built with plain SVG and JavaScript served by the server (no CDN), so it works on an offline site, and it stays responsive with about 500 devices by throttling animations under heavy traffic.

### 10.3 As built (server v1.31 in the Routing Project, 29 November 2026)

| Part | File | What it does |
|---|---|---|
| Schema | `messages.proto` = `sensor.proto` = firmware `sensor.proto` (identical, as `test_watchdog_schema` requires) | `Routing_Node` (STATUS field 41), `Gateway_Topology`, `Gateway_Traffic` with `target` (final destination, field 9), `Gateway_Status` |
| Topics | `region_topics.py`, `input_validation.parse_gateway_topic` | subscribes `wiot/+/+/gateway/+/topology`, `…/traffic` and `…/status`; gateway IDs 1..1022, no leading zeros; any other suffix is rejected |
| Store | `routing_store.py` (`routing.db`, every row keyed by company and region) | assembles topology pages per snapshot sequence (an incomplete snapshot is used when the next one starts), keeps neighbours and reverse routes, counts per-origin sequence gaps (lost, late, duplicate, reboot jump above 100), estimates each node's report period, derives states (ok, late after 1.5 periods, silent after 3 periods or 30 min, no parent, rebooted for an hour after a counter reset) and persists alarm raise/clear transitions |
| Server | `server_web.py` | gateway topics are handled before the node topic parser and fail closed (one bad message is logged and dropped); STATUS with field 41 also feeds the store; `/api/routing/network`, `/api/routing/traffic`, `/api/routing/node/<id>` are scoped like `/api/node_latest`; Socket.IO `routing_traffic`, `routing_update`, `routing_alarm` go to the owning company room and the supervisor room only |
| Page | `templates/index.html` (Routing tab under Monitoring), `static/js/routing.js`, `static/css/style.css` | KPI strip, SVG map (tidy tree by hop depth, four or more leaves stacked in two or three rows, compact drawing above 40 devices, a separate "no path" row), live animation along the parent chain and the MQTT leg, inspector, "frame on air" decoder, alarm list, traffic table with a per-device filter, one-hour replay at 10/30/60x; dark and light themes; at most 16 animations at once, the rest counted as skipped |
| Demo | `routing_demo.py` | runs the real server on temporary databases and feeds a simulated 5-router, 24-sensor site through the MQTT handler, for a look at the tab without hardware |

Tests: `tests/test_routing_store.py` (16: paging, sequence accounting, states, alarms, validation, tenant isolation, the firmware's own nanopb bytes from `report_test.cpp --write`, the MQTT path, the APIs and the Socket.IO rooms) and `tests/test_routing_view.js` (layout, paths, compact mode, frame fields). Checked in the browser with `routing_demo.py`: map, animation, inspector, frame decoder, alarms, replay, both themes, no script errors.

Phase 3 added the gateway choice for commands (5.5) and the server's own echo subscription `wiot/+/+/gateway/+/cmd/+`, so routed commands still appear in message history. Not yet: there is no topology history (the replay draws the current tree), and the gateway's "frame on air" has no payload length (the traffic record does not carry it).

## 11. Verification

| Level | What | Pass criterion |
|---|---|---|
| Codec | Golden frame vectors shared by C++ and the server's Python codec | byte-identical encode/decode, CRC, bounds |
| Core | Unit tests of every table and state machine | all rules of section 5 |
| Scenarios | The ten flow scenarios on the simulator: discovery, reading with ACKs, lost ACK, weak link, router failure, gateway failure, command, stale route and sleeping node, router reboot, power cut | the same outcome as the flow's "V5 + review fixes" |
| Scale | Simulated 50 / 100 / 200 nodes | delivery ratio and latency reported against the section 6 targets |
| Interop | Co-simulation of the Arduino and CubeIDE firmwares (as today, extended to routing) | both directions, every role pair |
| Server | Ingest, de-duplication, gateway choice for commands, Routing tab | automated tests plus a browser check |
| Bench | Leaf → router → gateway → server, then router failure and gateway failover | real frames on the Routing tab; latency measured. Plan: [WIOT_ROUTING_BENCH_TEST_PLAN.md](WIOT_ROUTING_BENCH_TEST_PLAN.md) (30 Nov 2026) |

## 12. Delivery plan

| Phase | Content | Exit |
|---|---|---|
| 1. Core — **done 29 Nov 2026** | Frame codec (C++ and Python), routing core, simulator, ten scenario tests, scale report | 46 scenario checks pass under 300 random seeds; 17 codec checks; server codec matches 12 golden vectors; scale results in 6.3 |
| 2. Uplink — **Arduino firmware done 29 Nov 2026** | Leaf, router and gateway roles on both firmwares; topology and traffic topics; server ingest | bench: leaf → router → gateway → server. Done: Arduino roles build, routed gateway loop and reports tested on the host. Open: CubeIDE port, server ingest, bench |
| 3. Downlink — **built 29 Nov 2026 for always-on nodes** | Reverse routes, gateway-scoped commands, flood, mailbox, command lifetime | commands reach 2-hop and sleeping nodes. Done: gateway-scoped topics (firmware and server), server gateway choice, scenario 11 (broadcast through two gateways, stale-route failover, expiry), two engine rules from it (5.4). Deferred: sleeping routed nodes (5.6). Open: bench |
| 4. Routing tab — **built 29 Nov 2026** (section 10.3) | Map, animation, inspector, KPIs, alarms | live bench network shown correctly. Done: ingest, APIs, page, tests, demo. Open: bench network |
| 5. Robustness — **Arduino features built 30 Nov 2026** | Reboot counters, power-cut jitter, gateway failover, flash outbox, scale report | flow scenarios 5, 6, 9, 10 on the bench; simulator report |
| 6. Later options | Link cost, per-node keys and hop tag, WOR leaves under routers, separate channels per gateway, parent-local scheduling | as decided |

The MoM milestone "live demo, Nov 2026" was for 2 nodes and 1 gateway on Phase 1 boards; a routing demo needs at least one router in the middle.

## 13. Decisions needed

All decisions below were approved by the project owner on 29 November 2026 as recommended. D1, D2 and the MQTT layout of section 8 differ from the seniors' DDS and are to be shown to them.

| # | Decision | Approved resolution |
|---|---|---|
| D1 | ACK identification: the DDS reuses the message type with Length 1 | Own ACK type code (6) with a status byte, so ACKs and messages can never be confused |
| D2 | CRC-8 coverage: the MoM says "payload data" | The whole frame, header included: a corrupted address would otherwise misroute silently |
| D3 | Uplink final destination | Server sink `0x000` (as the DDS says); a gateway change never rewrites it |
| D4 | Address plan | 10-bit IDs 1–1022, unique gateway IDs (no more gateway = 0); renumber any node above 1022 |
| D5 | Network ID | 1 byte per site/region, replacing `0x4547` |
| D6 | Firmware targets | Both, Arduino and the CubeIDE port, sharing one routing core |
| D7 | Coordinated grants in routing mode | Off; random access with jitter and backoff as the DDS describes |
| D8 | Security in the first release | Keep today's shared-key envelope; per-node keys and the hop tag in phase 6 |
| D9 | Leaf power modes in the first release | NORMAL and RTC_PERIODIC with a receive window; WOR leaves in phase 6 |
| D10 | MQTT layout | Section 8: gateway-scoped `cmd`, `broadcast`, `topology` and `traffic`; `cmd_result` topic; retained heartbeat with Last Will |
| D11 | Parameters | B 90 s ±10 %, K 3, recovery 3 of 4, A ≈ 600 ms (measured), N 6, n 20, x 6, reverse expiry 3 report periods, duplicate cache 128 / 10 min, lifetime 10 min |
| D12 | Fragment handling | Every fragment routed and ACKed on its own; reassembly only at the destination |
| D13 | Deployment envelope | Bench demo: 1 gateway, 1 router, 2–3 nodes, 2 hops, 1-min reports. Field pilot (Mar 2027): 1–2 gateways, up to 8 routers and 50 nodes per gateway, 3 hops, Status every 10 min, full telemetry hourly (channel use ≈ 12 %). Design limit per gateway: 15 routers, 100 nodes, 4 hops, 15-min reports. **Air data rate 4.8 kbps** for routing deployments (decided 29 Nov 2026 after the phase 1 scale report, section 6.3: at 2.4 kbps this load collapses in some topologies); every E32 module of a site must use the same rate, and hop range is re-measured on the bench. Larger sites add a gateway per 100 nodes, on separate channels where their areas overlap. Table sizes: gateway 128 reverse routes; router 64 reverse routes, 20-frame queue, 6 neighbours, 128-entry duplicate cache. Valve nodes needing fast commands stay awake (NORMAL) or are routers. |

## 14. Risks

| Risk | Effect | Mitigation |
|---|---|---|
| Channel overload with many nodes or short report periods | collisions, retries, growing latency | capacity model, simulator report, report-period guidance, more gateways or channels |
| Router RAM/flash on the F401RC (128 KB limit with EEPROM emulation) | router build does not fit | fixed pools sized from measurements; trim LITE logging on routers |
| Gateway blocking on modem I/O | ACKs late, duplicate retries | ACK before publish, asynchronous publish (cooperative join already in place) |
| Routing loops after failures | frames circulate | hop count, duplicate cache, parent-ID check, rank withdrawal; simulator tests with three-router cycles |
| Sleeping leaf misses its window | command waits for the next report or expires | mailbox delivery right after the uplink ACK, measured window, lifetime reported to the server |
| Shared AES key | a compromised router can read traffic | per-node keys in phase 6 |
| E32 has no RSSI | no link-quality cost | loss rate from beacon history (phase 6) |
