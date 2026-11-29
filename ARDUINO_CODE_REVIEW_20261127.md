# Arduino Firmware Code Review — 27 November 2026

| | |
|---|---|
| Firmware | `Node/IoT_Node_Encrypted` (Arduino, STM32duino core 2.12.0) |
| Scope | All files changed since 22 Nov 2026: serial configuration console, MQTT/TLS, coordinated LoRa, single-frame uplink, gateway heartbeat and delivery tracking, ESP-AT gateway Wi-Fi, reply diagnostics |
| Method | Read the new and changed code; built every role with `--warnings all`; ran all 12 host test suites; confirmed each test failure by re-running with the factory role values |
| Result | No defect found in the new protocol, MQTT or Wi-Fi code paths. 5 defects fixed (1 behavioural, 2 latent, 2 diagnostic) plus 2 test-harness problems. Several professionalism improvements applied. Decisions still needed on the configuration defaults and coordinated-mode broadcasts. |
| Backups | `backups/before_arduino_review_20261127/` (every changed file, with `RESTORE.txt`) |

---

## 1. Overall assessment

The new code is careful and consistent with the rest of the firmware:

- **Bounded and non-blocking where it matters.**
  - `GatewayWifiLink` is a cooperative state machine with timeouts on every step.
  - `GatewayEspAtStream` drains the ESP UART in bounded slices, so LoRa service continues during Wi-Fi work.
  - `GatewayMqttReceive` validates MQTT framing and SUBACKs before PubSubClient sees a byte.
- **Defensive input handling.**
  - The serial console validates every field, stages changes in a draft, and saves only on `save`, with read-back verification and a reset.
  - The configuration record is versioned, checksummed and checked against the EEPROM map at compile time.
  - ESP-AT credentials are escaped on the gateway.
- **Reliable delivery.**
  - The gateway ACKs an uplink only after the frame is queued.
  - Duplicate uplinks are re-ACKed without being delivered twice.
  - Replies wait for a server receipt and expire after 5 min.
  - Commands are de-duplicated and superseded the same way the server does it.
- **Security posture.** MQTT/TLS verifies the broker with a provisioned CA on SIM800 and ESP8266, refuses IP-literal brokers, and refuses TLS unless the dedicated CA is marked as provisioned.

---

## 2. Verification results

### 2.1 Builds (`arduino-cli`, STM32F401 256 KB / 64 KB, example configuration, all four sensors on nodes)

| Variant | Result | Warnings in project code | Flash | Static RAM |
|---|---|---|---|---|
| LoRa node, coordinated | OK | 0 | 132,068 B (50 %) | 36,852 B (56 %) |
| LoRa node, uncoordinated | OK | 0 | 131,780 B | 36,188 B |
| LoRa node, LORA_WOR profile | OK | 0 | 132,068 B | 36,852 B |
| Direct-MQTT node, ESP8266 | OK | 0 | 118,788 B | 27,356 B |
| Direct-MQTT node, SIM800 | OK | 0 | 114,728 B | 27,300 B |
| Gateway, ESP8266 | OK | 0 | 77,932 B | 48,584 B (74 %) |
| Gateway, ESP8266 + TLS | OK | 0 | 78,132 B | 48,592 B |
| Gateway, SIM800 | OK | 0 | 80,124 B | 45,752 B |

Before the fixes the same builds reported 5 distinct warnings in project code (F3, F4, the unused helper and `crc16.h`); none remain. With the serial console enabled, every power profile is compiled into a node image because the profile can be chosen at run time. That is why the LoRa NORMAL and LORA_WOR builds are the same size.

Node builds need `-DAPP_LORA_GATEWAY_WOR_TX=0` with the current `AppConfig.h` defaults; without it they stop at `#error "APP_LORA_GATEWAY_WOR_TX is only valid on a LoRa gateway build"` (see finding O1).

### 2.2 Host test suites

| Suite | Current `AppConfig.h` (bench defaults) | Factory role values¹ |
|---|---|---|
| valve (factory fixture, as in `Validate-Release.ps1`) | PASS | PASS |
| mqtt_priority (36 checks) | PASS² | PASS |
| network_recovery, watchdog_counter, sensor_availability, rtc_supmea, wor_stop, flash_journal, gateway_heartbeat, debug_logging | PASS | PASS |
| remote_wake (75 checks) | FAIL — `#error` on `APP_LORA_GATEWAY_WOR_TX` | PASS |
| serial_config (4 profiles) | FAIL — `#error` on the gateway default role, then a retention assertion because SPI flash is off | PASS³ |

¹ Sensor node, node ID 1, gateway WOR TX off, as in the last tested release. ² Passed only after fixes F4 and T1. ³ With `APP_ENABLE_SPI_FLASH true`, the previous factory value; the retention option is hidden when the flash is disabled.

**Every test failure traces to the bench values in `AppConfig.h`, not to a code defect.**

---

## 3. Findings fixed in this review

| # | Severity | Location | Problem | Fix |
|---|---|---|---|---|
| F1 | **Medium (behaviour)** | `src/power/PowerManager.cpp`, `requestPowerDownCycle()` | Before sleeping in QUEUED mode the code requires a trusted RTC, but it tested the **compile-time** `AppConfig::kQueuedCommands`. QUEUED can now be selected at run time from the serial console, and then the check was skipped: the node could enter Standby with an untrusted RTC. All other power decisions already used the run-time mode. | Use `controllerPowerMode() == APP_COMPONENT_MODE_QUEUED`. Identical for compile-time QUEUED builds. |
| F2 | **Medium (field)** | `src/app/IoT_Node.cpp`, `connectWifiWithCredentials()` | TinyGSM's `networkConnect()` puts the SSID and password in quotes **without escaping** (`TinyGsmClientESP8266.h:355`). A direct-MQTT node whose password contains `"`, `,` or `\` could never join. The new console accepts such passwords; the gateway path already escaped them. | New `escapeAtString()` applies the ESP-AT escaping rule from `GatewayWifiLink.cpp` before the join. Over-long or CR/LF values are rejected with a log line. |
| F3 | Low (latent) | `src/third_party/ModbusMaster/ModbusMaster.cpp:82` | Upstream 2.0.1 bug: `requestFrom()` returns an uninitialised variable. Not called by the firmware. | Return the clamped quantity; marked `WIOT patch`. |
| F4 | Low (diagnostic) | `src/comm/TelemetryPayload.cpp:49` | `%u` given a `uint32_t` (`node_status`): a format mismatch, undefined behaviour by the standard. | Cast to `unsigned`; log text unchanged. |
| F5 | Low (robustness) | `src/comm/MQTT.cpp` gateway command intake | The supersession loop hard-coded the queue size (`% 8U`), so resizing the queue would silently corrupt it. An oversized command was logged as `command_queue_full`. | Use the queue's `kCapacity`; log `command_too_large bytes=… max=…`. The delivery phase reported to the server is unchanged. |

### Professionalism and maintainability

| Location | Change |
|---|---|
| `src/comm/GatewayDelivery.h` | `payload[49]` → `kGatewayCommandMaxWireBytes`, derived from `CMD_Message_size` and the PacketCodec envelope (version byte + IV + padded protobuf) |
| `src/app/GatewayApp.cpp` | Unnamed timings (3000, 5000, 1200, 2) → `kUplinkRepublishMs`, `kHeartbeatRetryMs`, `kGrantSpacingMs`, `kCommandsPerGrant`, each documented |
| `src/config/AppConfig.h`, `src/radio/LoraLink.cpp` | Coordinated-mode ACK timeout 2500 ms moved from a literal in `LoraLink.cpp` to `AppConfig::kLoraCoordinatedAckTimeoutMs`, next to `kLoraFragmentAckTimeoutMs` |
| `src/power/PowerManager.cpp` | `scheduleFreshSensorCycle()` marked `unused` (every caller is behind a role or profile `#if`), removing a warning in gateway builds |
| `src/third_party/ModbusMaster/util/crc16.h` | `static` → `static inline` in a header, removing `-Wunused-function` in every file that includes it |

### Test-harness fixes

| # | Location | Problem | Fix |
|---|---|---|---|
| T1 | `tests/mqtt_priority/run_tests.ps1` | Windows PowerShell 5.1 with `ErrorActionPreference = 'Stop'` turns any compiler stderr into a terminating error. A warning inside the installed PubSubClient library (outside this repository) aborted the suite after its scenarios had passed. | `Invoke-LibraryCompile` runs the two library builds with `Continue` and judges them by `$LASTEXITCODE`, as `WIOT_STM32CubeIDE/Tests/host_parity/run_all.ps1` already does |
| T2 | `tests/flash_journal/fakes/LoraConfig.h` | Needed the new `kLoraCoordinatedAckTimeoutMs` | Added, with the production value 2500 ms |

---

## 4. Open findings (need a decision)

| # | Impact | Finding | Recommendation |
|---|---|---|---|
| **O1** | **High (build & test)** | `AppConfig.h` defaults are now one bench device: role = gateway, node ID 2, `APP_LORA_GATEWAY_WOR_TX 1`, SPI flash off, TUF off, raw-frame/reply/RS485 dumps on. Consequences: (a) any **sensor-node build fails** unless WOR TX is also switched off; (b) 2 of 12 host suites fail; (c) a node's console "defaults" contain `gatewayWor = 1`, which `RuntimeConfig::validate()` rejects. | **Decision (27 Nov 2026): keep `AppConfig.h` as the bench configuration.** When switching `APP_ROLE` to a sensor node, also set `APP_LORA_GATEWAY_WOR_TX` to `0` (or build with `-DAPP_LORA_GATEWAY_WOR_TX=0`). Run `remote_wake` and `serial_config` with the sensor-node values, including `APP_ENABLE_SPI_FLASH true`, or expect them to fail. |
| **O2** | **Medium (function)** | With `APP_LORA_COORDINATED 1` (the default) the gateway **rejects every broadcast command** (`broadcast_requires_unicast_in_coordinated_mode`), e.g. a broadcast STIME from the server. | Either fan a broadcast out as one unicast per roster node, or document that the server must send per-node commands in coordinated mode. |
| O3 | Low (radio time) | `APP_LORA_COORDINATED_NODES 1, 2 ,3` lists node 3, which is not on the bench. Every 30 s the gateway grants node 3 and holds MQTT work for up to `kStartWindowMs` (5 s). | List only installed nodes (and fix the spacing `1, 2, 3`). |
| O4 | Low (operations) | While the serial console is open at run time, `loop()` returns early. LoRa, MQTT and sensors pause for up to the 180 s idle timeout, and each keystroke extends it. | Intended for commissioning; document it, or log `config_session_open` so a paused gateway is visible. |
| O5 | Info | Gateway static RAM grew from 30.4 KB to **48.6 KB** (`g_replies` + `g_statuses` 10.9 KB, ESP stream 2.7 KB), leaving ≈ 17 KB for stack and heap. LoRa-node flash grew from 105 KB to **132 KB**. | Fine today. The figures in `FREERTOS_PORTING_STUDY.md` predate these features and must be refreshed before any RTOS decision. |
| O6 | Info | The STM32CubeIDE port has none of the new features (TLS, console, coordination, `TransportUplink 0xF2`, `UplinkGrant`, heartbeat). `Tools/arduino_sync/sync_from_arduino.py --check` now stops in `gen_storage.py` (assertion on an include path). | Decide which firmware is the reference; resync the port or retire the parity tooling. |
| O7 | Style | Run-time settings are mutable globals with constant-style names (`AppConfig::kNodeId`, `kEnableTufSensor`, …), which suggests they never change. | Rename in one pass (e.g. `g_nodeId`) after O6 is decided, because the CubeIDE port and its tools share these names. |
| O8 | Style | The gateway boot line prints `node=<node ID>`, which means nothing on a gateway. | Print `gateway=<ID>`; left unchanged to keep log parity with the CubeIDE port. |
| O9 | Info | `GatewayWifiLink`: a UART fault during a join also advances to the next credential source; coordinated mode gives the first fragment a single attempt (by design: it is retried on the next grant). | None required; noted for maintainers. |

---

## 5. Files changed

| File | Change |
|---|---|
| `src/power/PowerManager.cpp` | F1; unused-helper attribute |
| `src/app/IoT_Node.cpp` | F2 |
| `src/third_party/ModbusMaster/ModbusMaster.cpp` | F3 |
| `src/third_party/ModbusMaster/util/crc16.h` | `static inline` |
| `src/comm/TelemetryPayload.cpp` | F4 |
| `src/comm/MQTT.cpp` | F5 |
| `src/comm/GatewayDelivery.h` | named command size |
| `src/app/GatewayApp.cpp` | named timings |
| `src/config/AppConfig.h` | `kLoraCoordinatedAckTimeoutMs` (bench defaults untouched) |
| `src/radio/LoraLink.cpp` | uses `kLoraCoordinatedAckTimeoutMs` |
| `tests/mqtt_priority/run_tests.ps1` | T1 |
| `tests/flash_journal/fakes/LoraConfig.h` | T2 |

The private `src/config/AppConfig.cpp` and `src/config/AppSecrets.h` were not read or changed. All builds used copies of the `*.example` files.
