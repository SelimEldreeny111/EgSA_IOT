# CubeIDE parity acceptance tests

Host-side tests that check the native port in `WIOT_STM32CubeIDE` against the tested
Arduino firmware (`Node/IoT_Node_Encrypted`) and the WIOT server. No hardware, network
connection or credentials are needed, and nothing in the repository is written.

```powershell
powershell -ExecutionPolicy Bypass -File WIOT_STM32CubeIDE\Tests\host_parity\run_all.ps1
```

Requirements: a host `g++` (MinGW-w64 tested) and Python 3 with the server's packages
(`protobuf`, `cryptography`, `paho-mqtt`). Only the `*.example` AppConfig/AppSecrets
files are used; they are copied into a temporary folder for the build.

The suite compares fixed build profiles, so it builds with `APP_ENABLE_SERIAL_CONFIG=0`
and expects the shipped sensor-node defaults in `Core/Inc/config/AppConfig.hpp`
(`APP_ROLE_SENSOR_NODE`, `APP_UPLINK_LORA_TO_GATEWAY`, `APP_NODE_ID 1`,
`APP_LORA_GATEWAY_WOR_TX 0`). If that file holds bench values, run the suite on a copy
with those four lines reverted, laid out as `<copy>/WIOT_STM32CubeIDE` next to
`<copy>/Node/IoT_Node_Encrypted` (including its `tests/` folder).

| Suite | What runs | What it proves |
|---|---|---|
| End to end | The port's real `PacketCodec`, `TelemetryPayload`, `CommandHandler`, `AppState`, `Rtc`, `BatteryMonitor`, AES and nanopb, built on the PC with `fakes/` replacing the HAL; frames are decoded with the server's own `mqtt_impl`, `messages_pb2`, `input_validation`, `flow_schema` and `region_topics` | Envelope and schema compatibility, command effects against the Arduino's rules, topic contract, server classification of failed reads |
| RTC | The port's `Rtc.cpp` against an emulation of HAL v1.8.5 RTC BCD conversion | Calendar round trip for 35,062 times across 2000–2099 |
| Gateway (×5) | `gw_test.cpp`: the port's `GatewayApp.cpp`, `GatewayMqtt.cpp` and `EspAtMqttClient.cpp` against a scripted ESP-AT emulator, built for legacy and coordinated LoRa and for the three TLS modem setups | The Arduino gateway contract: cooperative Wi-Fi join (LoRa served while the ESP boots, joins or is offline; `_CUR` fallbacks for Non-OS AT), client ID `<client>-gateway-<id>`, QoS 1 subscriptions to `+/cmd`, `broadcast` and `+/receipt` with SUBACK check, PUBACKs, delivery events, correlated replies republished until the server receipt (5 min expiry), command validation, de-duplication, supersession, queue expiry and queue full, heartbeat, keepalive, reconnect, SUBACK refusal, roster grants, TLS trust setup and the SSL link |
| Reset counters | `counters/counter_boot.cpp`, built twice: the unmodified Arduino `WatchdogResetCounter.cpp`/`PowerResetCounter.cpp`, and the port's generated `Watchdog.cpp` + counters booted through `captureHardwareResetCause()`/`initializeHardwareWatchdog()` with RCC/PWR flags faked (`fakes/fake_iwatchdog.cpp`). One process per boot on a shared 8 KB EEPROM image | Identical counts and byte-identical EEPROM images, also when boots alternate between firmwares; identical classification for all 256 reset-flag/Standby combinations; the port arms the IWDG and clears the reset flags; commands 7/8 on the port's real `CommandHandler` (under the `ResetCounterStorage` watchdog stage) |
| Supmea | `supmea/`: the unmodified Arduino `SupmeaSensor.cpp`, `FlowMeterManager.cpp`, `SupmeaPeriodAccumulator.cpp` and `RTC.cpp` (with the Arduino's own `tests/rtc_supmea/fakes`) against the port's equivalents, fed the same Modbus register replies | Bit-identical metrics, Modbus retry/delay behaviour and persisted backup/EEPROM state across multi-boot scenarios in 6 build variants (including the configured flow units L/h and kg/h, a rejected mass unit); identical calendar keys |
| SPI-flash journal | `archive/make_archive_tests.py` derives the Arduino `tests/flash_journal/archive_test.cpp` for the port (HAL SPI1/CS# attached to the same S25FL064L byte model) | All Arduino archive scenarios pass on both and leave identical 8 MB flash contents; Arduino `journal_test.cpp` passes on the port's journal |
| Power manager | The Arduino `tests/wor_stop` and `tests/remote_wake` programs built with the Arduino `PowerManager.cpp` and, via `power_shim/`, with the port's | Same results on both for every WOR-Stop and REMOTE_WAKE scenario |
| Arduino sync | `Tools/arduino_sync/sync_from_arduino.py --check` | Generated modules still match the Arduino sources |
| Valve | The Arduino `tests/valve/valve_test.cpp` (it includes the driver source) on the Arduino driver and, via `valve_shim/`, on the port's | Same results on both for all 14 valve scenarios |
| Direct-MQTT node (×2) | `mqtt_node_test.cpp`: the real `MqttNode`, `EspAtMqttClient`, `WifiCredentialStore`, `CommandHandler` and `TelemetryPayload` against a scripted ESP8266 (ESP-AT) and SIM800 modem; `mqtt_node_e2e.py` decodes every published frame with the server's modules | Bring-up AT sequence, client ID and subscriptions, Status and command replies on the server topics, reply priority over Status, link-loss recovery, Wi-Fi fallback from the EEPROM image, stage-1 modem reset, ESP8266 deep sleep |
| LoRa co-simulation (×4) | The real Arduino `src/radio/LoraLink.cpp` and the real CubeIDE `Core/Src/radio/LoraLink.cpp` compiled into one process, in coordinated and legacy LoRa mode | Wire-level interoperability in both directions (Arduino gateway + CubeIDE node, Arduino node + CubeIDE gateway): single-frame `TransportUplink` up to 219 data bytes and fragments above, `UplinkGrant`, and a lost ACK (one attempt in coordinated mode; resend and gateway re-ACK without a second delivery in legacy mode) |

Every check encodes the Arduino reference behaviour or the server contract, so each
open finding in `Documentation/Validation/CUBEIDE_PORT_AUDIT_20261119.md` shows up as
`FAIL`. The script exits 0 only when every suite passes.

`fakes/main.h` and `fakes/platform/Stm32Platform.hpp` replace the HAL-facing headers with
the same API: UART output is captured, input is queued, and time is simulated.
Tools that are not about the watchdog link `fakes/fake_watchdog.cpp` (stage marks and
servicing recorded, reset counts from the real generated counters). The power and valve
shims map the port's `platform/DebugLog.hpp` onto the Arduino's own `src/platform/DebugLog.h`,
so both sides of those tests log through the same code.
