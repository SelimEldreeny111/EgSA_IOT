# WIOT STM32 Arduino firmware handoff

## Flashing and testing operator manual

The 8 November manual is published on `feature/2026-11-08-flashing-test-manual`
at `e508c6f99175f3d14823e44dd336cdadb9e1b8c6`. Open
Documentation/FlashingAndTesting/WIOT_STM32_Flashing_and_Test_Manual_V1.0.docx
for six board profiles, SWD flashing, recovery and twenty test groups.
This update leaves the runtime and the local bench configuration unchanged.

## Current documentation edition

Published on 8 November 2026 at commit 9800acc33a5654aff64c4d3ee858292a0c83270f
on feature/2026-11-07-documentation-refresh. The runtime baseline is c604aa6.

The current design is Documentation/NodeSoftwareDesign/WIOT_STM32_Node_Software_Design_V1.2.docx.
It describes independent WOR deadlines, offline report priority, both gateway
command subscriptions and debug settings. The earlier local Word file is preserved.

Editable detailed flows are in Documentation/Flowcharts/output/pptx/WIOT_Project_Flowcharts_Editable_20261107.pptx.
The audience overview is Documentation/SystemOverview/output/WIOT_Software_Overview_Simple_v2.1.pptx.
See Documentation/Validation/DOCUMENTATION_REFRESH_20261107.md for verification.


You are joining the WIOT project as a second engineering agent. I will provide the Arduino STM32 firmware in the `IoT_Node_Encrypted` folder. Read the code and use this prompt as a map of the project. Your first task is to understand the baseline. Reply with a brief confirmation of the build profile and the main firmware paths you identified, then wait for my next instruction. Treat this as a read-only orientation. Ask about an ambiguity only if it blocks understanding the supplied code.

## Project and source baseline

WIOT is a field telemetry system running on an STM32F401 board using the STM32 Arduino core. The same sketch has two compile-time roles. A sensor node reads RS485 instruments and a battery ADC, accepts commands, stores sampled measurements, and reports them over LoRa or direct MQTT. A LoRa gateway bridges radio messages to MQTT and routes MQTT commands back to nodes. The gateway uses the same STM32 Arduino code with a different role and pin assignment.

The entry point is `IoT_Node_Encrypted.ino`. The delivered sketch normally lives at `Node/IoT_Node_Encrypted/`. Paths below are relative to the sketch folder. This handoff follows the 4 November 2026 system review, including the offline sensor reporting fix and gateway regional broadcast subscription. The working copy has its own deployment configuration. Read the supplied `src/config/AppConfig.h` first and use active definitions and derived conditions as the source of truth. Older comments and guides can show previous bench profiles, node IDs, timings or buffer sizes.

The working profile at handoff is:

| Setting | Current value |
| --- | --- |
| Role and uplink | `APP_ROLE_SENSOR_NODE`, `APP_UPLINK_LORA_TO_GATEWAY` |
| Identity | Company `Company_1`, region `Region_1`, node ID 3, sensor ID 3 |
| RS485 instruments | All polling flags are false for this bench test. Configured addresses are TUF 1, Supmea 2, HNDA 3 and Sondas 4. |
| Startup scheduling defaults | Sample every 10,000 ms and report every 15,000 ms. Server commands can change both runtime periods independently. |
| Controller and LoRa power | `APP_COMPONENT_MODE_LORA_WOR` with radio `APP_COMPONENT_MODE_WAKE_ON_RADIO`, UART RX wake, and application scheduling enabled |
| Timing under WOR | 15-second watchdog service heartbeat, 5,000 ms command window, and 20 seconds configured for the legacy combined sleep cycle |
| Flash and RTC | External SPI archive enabled, Cairo calendar policy selected, RTC trust requires verified time sync |
| Diagnostics | FULL via `APP_ENABLE_DEBUG=true`, `APP_DEBUG_LITE=false`, `APP_DEBUG_RAW_FRAMES=false` |
| Command replies | `APP_ENABLE_COMMAND_ACK_REPLIES=true` |
| Valve | Valve enable macro is true. The effective valve output is disabled in this LoRa profile because PC13 is reserved for LoRa AUX. |

The node header ships with `APP_LORA_GATEWAY_WOR_TX=0`. A separately built gateway serving sleeping WOR nodes requires that flag enabled and the gateway controller in NORMAL mode. Check the supplied configuration before assuming which role is compiled or what is currently flashed on a device.

## Code map and build inputs

| Location | Responsibility |
| --- | --- |
| `IoT_Node_Encrypted.ino` | Hardware serial objects, setup, main loop, scheduling, priority and LoRa command dispatch |
| `src/config/AppConfig.h` | Role, uplink, identity, sensors, pins, power policies, buffers, feature switches and compile-time compatibility checks |
| `src/app/IoT_Node.cpp` and `GatewayApp.cpp` | Role-specific initialization, modem connection policy and gateway forwarding loop |
| `src/app/AppState.*`, `SensorPollCycle.h`, `FlowMeterManager.*` | Shared runtime measurements, independent sampling/send clocks, cooperative sensor polling, flow normalization and validity |
| `src/app/SupmeaPeriodAccumulator.*` and `src/devices/RTC.*` | Trusted time, calendar keys and persisted period consumption |
| `src/devices/` | RS485 bus arbitration, four instrument drivers, battery sensing and latching-valve output |
| `src/comm/` | MQTT transport, bounded send queues, topic checks, command execution, replay protection, packet encoding and sensor mapping |
| `src/radio/LoraLink.*` and `AS32_Config.h` | Radio module control, wire framing, fragmentation, acknowledgements, reassembly and wake modes |
| `src/storage/` | S25FL064L driver, recoverable journal, sample capture and history export |
| `src/power/` | Controller and radio power state machines, RTC deadlines, wake handling and sleep admission |
| `src/platform/` | IWDG, reset cause, persistent counters and debug macros |
| `src/generated/sensor.proto` and `sensor.pb.*` | On-wire schema and generated nanopb code |
| `src/third_party/` and `tests/` | Bundled ModbusMaster and nanopb code, plus host fixtures and regression suites |

The sketch uses Arduino C++, HardwareSerial, the STM32 core HAL where needed, STM32duino RTC, IWatchdog, TinyGSM, PubSubClient and AESLib. The reviewed environment used STM32 core 2.12.0, STM32duino RTC 1.9.0, TinyGSM 0.12.0, PubSubClient 2.8 and AESLib 2.3.6. `build_opt.h` sets the serial RX and TX buffers to 512 bytes and must travel with the sketch. The regression compile used `STMicroelectronics:stm32:GenF4:pnum=BLACKPILL_F401CC`. For a physical upload, confirm the actual board selection and pin mapping for the supplied STM32F401 hardware.

Real installations supply local `src/config/AppConfig.cpp` and `src/config/AppSecrets.h`. The example files show the required definitions. Topic strings should derive from the public identity macros so the route and payload identity agree. Use placeholder values for orientation and compile checks. Treat live credentials and AES keys as private.

## Startup, scheduling and shared state

`setup()` first initializes valve safety pins where applicable, captures reset cause and calls `powerManagerEarlyBoot()`. Capturing reset cause before the power manager clears wake flags is important for distinguishing Standby from power loss or IWDG resets. The early power hook can consume a checked reset-to-Standby handoff before IWDG is armed. Normal active startup then initializes IWDG, calls `setup_Init()` or `gatewaySetup()`, initializes the archive and power manager, and registers the foreground command callback for RS485 waits.

The sensor loop is cooperative. Read it in this order:

1. Service IWDG at a main-loop progress checkpoint. In REMOTE_WAKE, the power manager can admit a short foreground pass or return the CPU to idle.
2. Drain LoRa commands or service MQTT ingress and queued replies before routine work. An accepted command pass can defer sampling and status. On direct MQTT, the command priority logic can drop a pending routine Status to make room for a command reply.
3. Advance the archive state machine. Start a sensor cycle when the sample clock is due and power and command gates allow it. Refresh battery voltage and poll one enabled sensor per foreground pass in the TUF, Supmea, HNDA, Sondas sequence, skipping disabled devices.
4. Finish the entire sensor cycle before capture. `TelemetryArchive::capture()` takes a completed snapshot. The power manager is notified when a partial cycle is still active.
5. When the independent send clock is due and command work, partial acquisition and pending writes permit it, build a periodic Status and send it on LoRa or enqueue it for MQTT. Give an overdue report the completed snapshot before starting another acquisition. This lets Status continue when Modbus retries run longer than the sampling interval. Feed the send result into the power policy.
6. Service newly arrived commands and queued sends. Bulk flash history is low priority, with at most one eligible logical packet per pass. The loop ends with power management and watchdog progress.

`AppRuntimeState` owns the sampling and transmission periods in milliseconds, their last-run timestamps, the last RTC timestamp, battery voltage, configured sensor mask/count, separate TUF and Supmea measurements, separate soil groups and valve state. Keep rate units clear. The commands accept seconds and the scheduler stores milliseconds. The send deadline can arrive without a new sample. Use wrap-safe elapsed-time comparisons for Arduino ticks.

## Sensors, RTC and mapping

The Modbus RTU sensors share `Serial1` at 9600 baud, 8N1. PA8 controls the RS485 transmit direction. `Rs485Bus.cpp` sets a silent interval and DE turnaround, returns the transceiver to receive, and services a rate-limited command hook during eligible waits. The hook pauses watchdog servicing so a stalled Modbus read cannot mask itself by repeatedly feeding IWDG. Each enabled device must have a distinct configured slave address.

- **TUF** uses holding registers with low-word-first 32-bit values. `TufSensor.cpp` reads live flow and velocity from the block starting at `0x0000`, status/error from `0x0047`, day/month totals from `0x007C` and year totals from `0x0090`. The meter supplies the period totals directly. Optional register failures and core measurement validity are tracked separately.
- **Supmea FMC240** uses high-word-first floats. Holding registers 90–95 contain cumulative forward, reverse and net readings. Registers 98–107 supply the live group, including flow/velocity and associated metadata. `FlowMeterManager.cpp` normalizes supported volumetric flow units to m³/h and maps cumulative values to integer liters for period logic.
- **HNDA** reads temperature and moisture from registers 0 and 1. Temperature is signed. Both values are divided by 10.
- **Sondas** reads temperature, moisture and EC from registers 0, 1 and 2. Temperature is signed. Temperature and moisture are divided by 10, and EC has scale 1 in the supplied profile.
- **Battery** uses PA0 and a configured divider of 21.6 kΩ high and 9.8 kΩ low. `BatteryMonitor.cpp` averages 16 conversions with a 12-bit ADC configuration, then applies reference voltage, divider and calibration settings.

The RTC stores UTC. A placeholder boot epoch can initialize the calendar but carries no trust. `syncRTCFromEpoch()` validates the epoch, updates and verifies the RTC, and records trust in the backup domain. Calendar grouping uses `getCalendarPeriodKeys()` with UTC, fixed-offset or Cairo logic selected in `AppConfig.h`.

Supmea day, month and year consumption comes from deltas of the cumulative forward counter. The accumulator maintains a baseline and classifies period quality, handles reset/noise/time corrections and may estimate the share of a delta that belongs to a new period. Checksummed RTC backup state preserves working progress, with an EEPROM-backed checkpoint for durable recovery. Keep the distinction between meter totals, period totals and instantaneous flow when changing this code.

`SensorPayloadMapper.h` maps valid groups to protobuf. TUF occupies the primary flow fields when enabled. If only Supmea is enabled it occupies the primary fields. When both are enabled, Supmea goes into `secondary_flow_meter`. HNDA and Sondas always have separate fields. Invalid latest reads produce zeroed fields and false validity flags for the failed group. The configured sensor mask describes enabled hardware and the validity fields describe acquisition success. An explicitly selected archived sample retains its original measurements and timestamp.

## Application protocol, MQTT and command execution

The protobuf schema includes `CMD_Message`, `Status_Message`, `Telemetry`, `FlowReading`, `FlashLogInfo` and `HistoryInfo`. Periodic reports are Status messages. Requested telemetry, command acknowledgements and archive packets use Telemetry. Important fields include node ID, epoch, sensor flags, sample source and sequence, power state, valve state, reset counts, and command or archive correlation.

`PacketCodec.cpp` encodes protobuf and applies AES-CBC with block padding. The active envelope is a one-byte protocol version (1), a 16-byte packet IV, and ciphertext. The decoder checks the version, lengths, padding and protobuf decode before dispatch. The codec buffer is 640 bytes and the MQTT packet buffer is 1024 bytes. Keep schema field tags and envelope compatibility in mind. This envelope has no authentication tag and its IV source is not cryptographically secure. Successful decode and LoRa CRC serve different purposes from cryptographic authentication.

MQTT routes are case-sensitive and scoped by company and region:

| Message | Route |
| --- | --- |
| Periodic Status | `wiot/{company}/{region}/{node}/status` |
| Telemetry, command reply, history | `wiot/{company}/{region}/{node}/data` |
| Direct command | `wiot/{company}/{region}/{node}/cmd` |
| Regional broadcast | `wiot/{company}/{region}/broadcast` |

The gateway subscribes to `wiot/{company}/{region}/+/cmd` and `wiot/{company}/{region}/broadcast`. The direct MQTT node subscribes to its own command topic and the regional broadcast topic. For direct commands, topic node and decoded payload node must match. The gateway forwards the original encrypted command bytes as direct or broadcast LoRa traffic according to the parsed route. It forwards complete radio uplinks to the Status or data topic using the radio source node ID. Use each board's boot log to confirm its flashed ID when testing nodes 2 and 3 together.

`MQTT.cpp` coordinates TinyGSM and PubSubClient. TinyGSM is the AT/UART owner. `CachedTinyGsmClient.h` and `VerifiedBufferedClient.h` support buffered, checked transport. `PriorityPublishQueue.h` gives command replies precedence over routine Status. Despite the `asyncPublishStep()` name, this is foreground cooperative queueing. The underlying modem write may block for a bounded operation. MQTT callback work queues replies instead of publishing recursively. A partial write can invalidate the connection and trigger recovery, with command replies retained for retry according to the queue logic. A successful local QoS-0 write indicates local acceptance. Server persistence has a separate acknowledgement for history.

For direct IP, `connectNetwork()` handles cellular registration and packet data or Wi-Fi connection. Wi-Fi uses configured credentials first and then the verified saved fallback. FULL debug also allows serial Wi-Fi provisioning. The retry policy counts returned network failures. Ten failures trigger a modem recovery reset. Ten more trigger modem reset plus controller recovery. Successful network connection clears the stages. Broker-only failures follow the MQTT reconnect logic.

Both LoRa and MQTT dispatch to `CommandHandler.cpp` and the relevant power or archive handler. `CMD_Message` carries `node_id`, `cmd_id`, `cmd_data` and `request_id`. Follow the entry path for special GOSTM, WAKE and HISTORY_ACK dispatch as well as the ordinary switch.

| ID | Name | Meaning |
| --- | --- | --- |
| 1 | SRATE | Set sample period in seconds, 10–86,400 |
| 2 | STRAN | Set routine transmission period in seconds, 10–86,400 |
| 3 | STIME | Set UTC epoch seconds and establish RTC trust after verification |
| 4 | GOSTM | Return telemetry from the current cached snapshot, without initiating a fresh Modbus cycle |
| 5 | VALVE | Request closed/open with data 0/1, subject to effective pin ownership and commissioning |
| 6 | WAKE | Request an active lease under supported power policies. Data 0 selects the default. Explicit seconds are bounded to 86,400. |
| 7 | CLEAR_POWER_RESETS | Clear the power-on/brownout counter with a direct command, data 0 and nonzero request ID |
| 8 | CLEAR_WDT_RESETS | Clear the IWDG counter under the same targeting rules |
| 9 | CLEAR_FLASH | Start a new journal generation with trusted time and data 0 |
| 10 | FLASH_STATUS | Return journal status and capacity/erase information |
| 11 | FLASH_LAST | Return the latest committed retained measurement with original time and sequence |
| 12 | FLASH_TODAY | Begin acknowledged export of the retained records for the node's current calendar day |
| 13 | FLASH_CANCEL | Cancel a history transfer |
| 14 | HISTORY_ACK | Server-to-node history acknowledgement using the transfer request ID and packed phase/index |

The bounded `CommandReplayCache` returns the previous result for a repeated matching ordinary request and detects a reused ID with different intent. Treat persistent archive clear identity and WAKE lease replay rules as separate mechanisms. Automatic action replies follow `APP_ENABLE_COMMAND_ACK_REPLIES`. GOSTM, FLASH_STATUS, FLASH_LAST and FLASH_TODAY have explicit response semantics even when automatic action replies are disabled. Internal HISTORY_ACK does not generate its own reply. Use the application command ACK result and request ID to understand execution separately from local transport acceptance.

## LoRa link and gateway

`AS32_Config.h` handles the E32/AS32 UART module configuration. The LoRa sensor node uses RX PA12 / TX PA11. Direct IP uses those UART pins in its alternative node build. The gateway uses LoRa RX PA10 / TX PA9 and the IP modem on PA12/PA11. Radio mode pins are PB2 and PB1. AUX is PC13. The standard installed E32 profile treats UART RSSI as unsupported.

`LoraLink.cpp` implements a binary serial transport around the encrypted application payload. It uses `EG` magic, wire version, network ID, type, source node, length and CRC-16. The working network ID is `0x4547`. A physical frame is at most 48 bytes, with a 10-byte header and 2-byte CRC. A fragment uses 9 bytes of metadata, leaving up to 27 bytes of application data per fragment. Reassembly tracks message identity, fragment index, total length and whole-message CRC, with bounded contexts and duplicate/timeout handling. Node uplinks use fragment ACKs with bounded waits/retries. Read `nodeUplinkRequiresAck()` for the directional policy. Gateway ID 0, logical frame type and source node are distinct from the encrypted command's target ID.

Keep three acknowledgement layers separate. A radio fragment ACK confirms a link fragment. An application command ACK identifies command execution and its result. HISTORY_ACK confirms the server stored a history packet and advances export. Gateway receive work prioritizes radio reassembly over operations that could delay it.

## Flash journal and history transfer

The archive uses an S25FL064L SPI NOR part with JEDEC `0x016017`, capacity 8 MiB and 4 MHz SPI in the supplied configuration. Pins are CS PA4, SCK PA5, MISO PA6 and MOSI PA7. `S25Fl064l` handles the chip, `TelemetryJournal` owns the durable storage format, and `TelemetryArchive` bridges snapshots, commands, downloads and sleep coordination.

- A complete sensor cycle enqueues a bounded canonical protobuf record with sample time/day and identity. The journal has two alternating 4 KiB metadata sectors. Each data sector has a header area and seven 512-byte slots. Record payload capacity is 472 bytes and total capacity is 14,322 records. CRC and commit-last writes allow recovery from incomplete programs. Program/erase work is stepped and verified in foreground.
- A blank chip reports Unformatted. Commissioning requires trusted RTC and an intentional direct CLEAR_FLASH. Generation changes invalidate older records at the logical level and reclaim sectors cooperatively. Retention is 24 elapsed hours from the generation start. FLASH_TODAY filters the retained set by calendar day. These are two different time boundaries.
- `buildEncryptedStatusPayload()` tries the latest committed sample. It retains that sample's acquisition epoch and sequence, overlays current valve/reset/power state, and sets stored-source flags. With an unavailable archive sample, it sends the explicitly flagged live fallback. FLASH_LAST has its own storage availability rules and serves historical measurement data.
- FLASH_TODAY freezes the day and upper sequence for one transfer. `TelemetryArchive::step()`, `packet()`, `published()` and `handle()` coordinate counting, sending, acknowledgement, retry, cancellation and completion. A record or terminal packet stays outstanding until the matching request ID and phase/index acknowledgement. Command 14 packs `(phase << 32) | index` into the 64-bit data field. The configured wait is 60 seconds with up to three attempts. Storage commands are direct-node scoped.
- Pending writes, recovery and active export can block sleep. Before eligible Stop or Standby, the flash enters deep power-down and resumes after wake. Read the current journal/power guards when changing this area.

## Power modes and watchdog

`PowerManager.cpp` is the central policy. `AppConfig.h` rejects invalid combinations.

| Profile | Behavior |
| --- | --- |
| NORMAL | Regular foreground work with the active transport available |
| RTC_PERIODIC | RTC Standby cycles, short command window and reset-based wake |
| REMOTE_WAKE | Reachable CPU Sleep with active communications, application deadlines and WAKE leases |
| LORA_WOR_STOP | RAM-retaining Stop with LoRa Mode 2 receive and RTC/radio wake |
| RTC_QUEUED | RTC Standby with a post-Status window for the server mailbox to dispatch queued commands |

The current WOR profile is schedule driven. `worNextWorkDelayMs()` uses the independent application deadlines and the power manager considers storage deadlines and the watchdog heartbeat. `runLoraWorStopCycle()` checks trusted RTC, quiescent work and radio/flash readiness. The configured UART RX interrupt wakes the STM32 while preserving the pin's UART alternate function across arming/restoration. AUX remains a radio readiness signal. The gateway's Mode 1 wake probe provides time for the receiver to restore clocks and return the radio to Mode 0 before the real command. The command window, active lease, pending link activity, partial sensor cycle and archive activity can postpone Stop.

Arduino ticks pause in Stop. `accountWorStoppedTime()` uses RTC elapsed time to account for time missing from the scheduling clocks. A heartbeat wake services IWDG and can return to Stop without sampling or sending. `APP_POWER_SLEEP_SECONDS=20` applies to the legacy combined-cycle choice and Standby scheduling where configured. The active `APP_LORA_WOR_USE_APP_SCHEDULE=true` path follows SRATE and STRAN. Standby restarts execution and uses a checked backup-domain handoff. Retained-RAM Stop has different reset and timer semantics. The cellular modem stays NORMAL in the current board policy.

IWDG is armed early with a nominal 30-second timeout. Watchdog servicing follows completed work or explicitly bounded progress. A call that stalls beyond the hardware deadline is recovered by reset. Record progress stages with the existing watchdog APIs when needed. `WatchdogResetCounter` and `PowerResetCounter` maintain separate verified EEPROM-backed counts. The power counter covers power-on/brownout classification, and Standby wake has its own classification. Current storage allocations are Wi-Fi 0–111, Supmea 128–183, IWDG counter 192–211, valve 212–231 and power counter 232–251. Check the separate RTC backup register assignments before introducing persistence.

## Valve and diagnostics

`ValveController.cpp` drives a commissioned TB6612FNG latching-valve configuration with PB9/PB15 direction and PC13 STBY. It records an in-progress/unknown state before a pulse, uses TIM10 for a hardware-timed cutoff, then verifies persistent final state. The driver checks configured pulse duration, polarity, minimum switching interval and pin ownership. The watchdog is not serviced during the active valve command pulse. Telemetry valve state uses 0 commanded closed, 1 commanded open, 2 unknown and 3 fault. Interpret the state as a software command outcome. LoRa and valve STBY share PC13 in this design, so the effective valve output guard matters even when its enable macro is true.

`DebugLog.h` controls diagnostic output through the sketch's `SerialMon` on PA2 TX / PA3 RX at 115200 baud. It prefixes foreground messages with active Arduino milliseconds, severity and module. OFF uses master false and compiles out logging calls and argument evaluation. LITE uses master true/lite true for startup/reset summaries, command receipt/results, telemetry sends, important archive transfer events and critical errors. FULL uses master true/lite false for detailed sensor, LoRa, power and flash activity. `APP_DEBUG_RAW_FRAMES` adds raw dumps in FULL. Logging flags are independent of command reply policy.

## Where to verify before later changes

Start with `IoT_Node_Encrypted.ino`, `src/config/AppConfig.h`, `src/app/AppState.h` and `src/generated/sensor.proto`. Trace the affected operation from ingress or scheduler through its handler, state, transport and power gates. Read the nearest implementation and host test before relying on an older guide.

Existing host suites under `tests/` cover `sensor_availability`, `rtc_supmea`, `mqtt_priority`, `network_recovery`, `wor_stop`, `remote_wake`, `flash_journal`, `watchdog_counter`, `valve` and `debug_logging`. The debug harness checks all flag combinations and exercises LoRa ACK bytes and MQTT command priority. Use targeted tests and compile the relevant Arduino role once I assign a change. Refer to `DOXYGEN_MAINPAGE.md`, `SPI_FLASH_TELEMETRY_GUIDE.md`, `LORA_WOR_APP_SCHEDULE_GUIDE.md` and `DEBUG_LOGGING_GUIDE.md` for supporting details.

For your initial reply, confirm the configured role, sensors, uplink and power profile, then summarize the startup, sampling, command, telemetry and archive paths in a few bullets. Report a verified configuration ambiguity if you find one. Wait for my next instruction before implementing anything.
