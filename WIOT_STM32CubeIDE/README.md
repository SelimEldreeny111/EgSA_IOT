# WIOT STM32CubeIDE native port

Native STM32CubeIDE/HAL port of the WIOT STM32F401RCT6 firmware. The tested Arduino firmware in `Node/IoT_Node_Encrypted` remains the reference. Since 20 November 2026 this port follows the reference's current wire, topic, schema and command contracts for the LoRa topology and carries its feature set: persistent reset counters, Supmea consumption accounting, the SPI-flash journal with history download, all power profiles with WAKE, the latching valve, the direct-MQTT sensor node, SIM800 and the Wi-Fi credential fallback, the FULL/LITE/off debug levels with the Arduino's structured events, the Arduino watchdog (crash-stage record, self-test, deliberate fast reset) and command servicing during Modbus waits. No Arduino feature is left unported (see *Arduino feature parity*).

The project builds two firmware images from the same source tree:

- **SensorNode** (`APP_ROLE=1`) reads the Modbus sensors (TUF, Supmea, HNDA, Sondas) and battery ADC, journals each sample to SPI flash, sends encrypted Status over E32 LoRa, executes commands 1-14 with correlated ACK replies, drives the latching valve and runs the selected power profile.
- **LoRaGateway** (`APP_ROLE=2`) bridges encrypted LoRa packets to MQTT through an ESP8266 running ESP-AT and forwards validated MQTT commands back to LoRa.

## Open and build in STM32CubeIDE

1. On a fresh clone, copy `Core/Src/config/AppConfig.cpp.example` to `AppConfig.cpp` and `Core/Inc/config/AppSecrets.example.hpp` to `AppSecrets.hpp`, then enter the Wi-Fi, broker and AES key values (these files are git-ignored).
2. **File > Import > General > Existing Projects into Workspace**, select this `WIOT_STM32CubeIDE` directory (do not copy it).
3. **Project > Build Configurations > Set Active**: SensorNode (node ID 1), SensorNode2 (same image with `APP_NODE_ID=2`) or LoRaGateway, then build. For a two-node test bench, see `TESTBENCH_2_LORA_NODES_1_WIFI_GATEWAY.md`.
4. Flash the ELF/HEX/BIN with STM32CubeIDE/ST-LINK.

Identity and sensors use the same build macros as the Arduino firmware (`APP_NODE_ID`, `APP_SENSOR_ID`, `APP_MQTT_COMPANY`, `APP_MQTT_REGION`, `APP_ENABLE_TUF_SENSOR`, `APP_ENABLE_HNDA_SENSOR`, `APP_ENABLE_SONDAS_SENSOR`, `APP_*_SENSOR_MODBUS_ADDRESS`, `APP_ENABLE_COMMAND_ACK_REPLIES`, `APP_DEBUG_RAW_FRAMES`). Set them in `Core/Inc/config/AppConfig.hpp` or as preprocessor symbols of the build configuration. Defaults match the Arduino: node 1, TUF only, addresses TUF 1 / HNDA 3 / Sondas 4.

CMake: `cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake [-DSTM32_GNU_BIN=<arm tools bin>]`; the default build type is Release (-Os), like the CubeIDE configurations.

## Hardware mapping

| Function | SensorNode | LoRaGateway |
|---|---|---|
| System clock | 25 MHz HSE, PLL 25/336/4 = 84 MHz (HSI fallback 16/336/4) | same |
| Watchdog | IWDG, `APP_WATCHDOG_TIMEOUT_US` (default 30 s), serviced with the Arduino stage marks | same |
| Debug console | USART2: PA2 TX, PA3 RX, 115200 | same |
| RS485 / Modbus | USART1: PA9 TX, PA10 RX, PA8 DE, 9600 | not used |
| E32 LoRa UART | USART6: PA11 TX, PA12 RX, 9600 | USART1: PA9 TX, PA10 RX, 9600 |
| E32 mode/control | PB2 M0, PB1 M1, PC13 AUX | same |
| IP modem (ESP8266 ESP-AT or SIM800L) | direct-MQTT builds only: USART6 PA11/PA12 instead of the E32 | USART6: PA11 TX, PA12 RX; ESP8266 115200 with PB7 ESP_EN, PB8 ESP_RST; SIM800L 9600 with PB0 RST |
| Battery input | ADC1_IN0: PA0 | not used |
| SPI-flash journal (S25FL064L) | SPI1: PA4 CS#, PA5 SCK, PA6 MISO, PA7 MOSI | not used |
| Latching valve (TB6612FNG) | PB12 STBY, PB9 AIN1, PB15 AIN2, TIM10 cutoff | not used |
| EEPROM emulation | flash sector 5, image 0x0803E000 (program limited to 128 KB) | same |

The E32 module is expected to be preconfigured as in the deployed system (transparent, UART 9600, 2.4 kbps air rate, 433 MHz channel). RSSI is not available on the E32-TTL-100 (`APP_LORA_MODULE_SUPPORTS_AS32_V3_RSSI 0`, as on the Arduino). `APP_LORA_NETWORK_ID` (default 0x4547, "EG") is the frame network ID and must match the Arduino nodes/gateways it talks to.

## Contracts shared with the Arduino firmware and the server

- Envelope `[0x01][16-byte IV][AES-128-CBC(PKCS#7(nanopb))]`; byte-identical ciphertext to the Arduino AESLib path.
- `Core/Inc/generated/sensor.proto` is the current schema, identical to the Arduino's (SHA-256 `75e9a9ca…f5a8`). The server copy in `Server/WIOT-Server-Web v1.31` (`5d79086c…a728`) lacks only the two gateway messages `Gateway_Status` and `Gateway_Delivery`; node messages are unchanged, so node traffic stays compatible. A server without `Gateway_Delivery` sends no receipts, so the gateway republishes each correlated reply every 3 s until its 5-minute expiry (the Arduino gateway does the same).
- LoRa: `EG` frames, CRC-16/CCITT, 640-byte logical messages, WakeProbe type 6 recognised. With `APP_LORA_SINGLE_FRAME_UPLINK` (default 1, as on the Arduino) a node Status or Telemetry of up to 219 bytes goes as one `TransportUplink` (0xF2) frame of up to 240 bytes with one ACK (index 0xFF); anything larger, and every downlink, uses ≤48-byte wire frames with 27-byte fragments and fragment ACKs (24 fragments, 32-bit mask). The gateway re-ACKs an uplink it already delivered (16-entry list), so a resend after a lost ACK is never delivered twice.
- LoRa scheduling: with `APP_LORA_COORDINATED` (default 1) the gateway grants the channel to the nodes in `APP_LORA_COORDINATED_NODES` (default 1, 2, 3) in turn with a two-byte `UplinkGrant` (type 7), at least 1.2 s apart and each node at most once per `APP_LORA_GRANT_POLL_MS` (30 s). A node sends Status, history and command-reply retries only inside its 2.5 s grant window, and its first frame gets one attempt (it retries on the next grant). Broadcast commands are refused in coordinated mode. Node and gateway must use the same two settings.
- MQTT (gateway): uplinks to `wiot/<company>/<region>/<node>/status` and `/data`, client ID `<kMqttClientId>-gateway-<APP_GATEWAY_ID>`. Subscriptions at QoS 1 to `.../+/cmd`, `.../broadcast` and `.../+/receipt`; the session is used only after a SUBACK grants QoS 1 to all three. Server messages are PUBACKed from the foreground pass (never while parsing), and retained messages are ignored. Commands are decrypted, the payload node must match the topic node, a repeated wire command within 120 s is dropped, a newer SRATE/STRAN/STIME/valve command supersedes a queued one, and a command not on the radio within 60 s expires (8-entry queue). Each step is reported as an encrypted `Gateway_Delivery` on `.../gateway/<id>/event` (1 queued, 2 dispatched, 3 decode failed, 4 queue full, 5 radio failed, 7 expired, 8 superseded, 9 reply queued). Correlated node replies are republished every 3 s until the server's `ServerPersisted` receipt on `.../<node>/receipt` matches them (5 min lifetime). A `Gateway_Status` heartbeat goes to `.../gateway/<id>/status` every `APP_GATEWAY_HEARTBEAT_SECONDS` (60 s) and right after each reconnect. A receive fault (refused SUBACK, PUBACK backlog, bad header) closes the session and resets the modem first.
- MQTT keepalive: pings follow outbound traffic and a missing PINGRESP drops the session. Network recovery of the ESP8266 gateway is the Arduino cooperative join (below); a direct-MQTT node keeps the staged recovery (Wi-Fi re-join after 3 broker failures, ESP hardware reset after 10 failed joins, controller reset after 10 more).
- Commands: SRATE/STRAN 10–86,400 s; STIME 2024-01-01 ≤ t < 2100-01-01 with read-back verification and the RTC trust marker in backup register DR14; replay cache for repeated `request_id`; Telemetry ACK replies with `command_ack_request_id/cmd_id/success`.
- Data: flow fields are zero with validity flags false until a valid TUF read; NaN/Inf registers are rejected; flow v2 metadata (`flow_meter_type`, validity, quality, alarm flags), `power_mode`=NORMAL, `power_state`=ACTIVE and `sample_time_valid` are reported as on the Arduino with the SPI-flash archive disabled.

## Persistent storage and reset counters

`platform/FlashEeprom` reproduces the STM32duino EEPROM emulation byte for byte: an 8 KB image at 0x0803E000, committed by erasing flash sector 5 and programming 32-bit words. The linker script limits the program to the first 128 KB (sectors 0-4) so a commit can never erase code. A board moved from the Arduino firmware keeps its records (Wi-Fi 0-111, Supmea 128-183, IWDG counter 192-211, valve 212-231, power counter 232-251).

`platform/WatchdogResetCounter`, `platform/PowerResetCounter` and `platform/ResetCause` are generated from the Arduino sources (include lines only): the same 20-byte record (magic `WDC1`/`PWC1`, version, count, inverted count, FNV-1a), saturation, blank/invalid handling and read-back verification. The generated `platform/Watchdog.cpp` captures `RCC->CSR` and `PWR_CSR.SBF` and classifies them with the Arduino `ResetCause::isPowerReset` rule (a Standby wake is never a power reset). The counts are sent in `wdt_reset_count`/`power_reset_count`, printed in the boot banner, and cleared by CLEAR_POWER_RESETS (7) / CLEAR_WDT_RESETS (8) under the Arduino rules (direct node, data 0, non-zero request_id; a failed flash commit is reported as failed and keeps the RAM count).

## Supmea SUP-FMC240 and calendar consumption

Enable with `APP_ENABLE_SUPMEA_SENSOR true` (address `APP_SUPMEA_SENSOR_MODBUS_ADDRESS`, default 2). `devices/SupmeaSensor` reads the totalizer block (registers 90-95) and the live block (98-107) as big-endian floats, with the Arduino retry policy (100 ms before every attempt, one retry for transport errors, none for Modbus exceptions). `app/FlowMeterManager` normalizes L/h..m3/s to m3/h (mass units are rejected), converts totals to 64-bit liters and feeds `app/SupmeaPeriodAccumulator`, which is generated from the Arduino source with only platform calls substituted. Day/month/year keys use the same calendar policy (`APP_CALENDAR_TIMEZONE`: Africa/Cairo with offline DST by default, UTC, or a fixed offset). The working copy lives in RTC backup DR0-DR13 and a checkpoint in the EEPROM image at 128-183, both byte-compatible with the Arduino, so consumption survives a move between the two firmwares. Supmea is sensor-mask bit 0x0008; with TUF also enabled, TUF stays the primary meter and Supmea is reported in `secondary_flow_meter`, as on the Arduino. Commissioning settings: `APP_SUPMEA_MAX_EXPECTED_FLOW_M3H` (jump rejection, 0 = off), `APP_SUPMEA_COUNTER_NOISE_LITERS`, `APP_FLOW_FLASH_CHECKPOINT_SECONDS`, `APP_RESET_SUPMEA_PERIOD_STATE`.

## SPI-flash journal and history download

`APP_ENABLE_SPI_FLASH` (default true, as on the Arduino) enables the S25FL064L journal on SPI1 (PA4 CS#, PA5 SCK, PA6 MISO, PA7 MOSI; mode 0; `APP_FLASH_SPI_HZ`, default 4 MHz, selects the fastest prescaler not above it, as STM32duino does: 2.625 MHz at 84 MHz PCLK2). `storage/TelemetryJournal` and `storage/NorFlash` are copied unchanged from the Arduino; `storage/TelemetryArchive` is generated from it with only include paths, logging and `millis()` substituted; `storage/S25Fl064l` keeps the Arduino opcodes, address checks and timeouts on HAL SPI. The sensor loop now follows the Arduino structure: one sensor per pass (`SensorPollCycle`, order TUF, Supmea, HNDA, Sondas), one journal snapshot per completed cycle, routine Status held while a journal write is pending and taken from the newest committed record (`stored_sample`; `live_fallback` when none), and at most one history packet per pass, last, held until the server's HISTORY_ACK. Commands 9-14 (CLEAR_FLASH, FLASH_STATUS, FLASH_LAST, FLASH_TODAY, FLASH_CANCEL, HISTORY_ACK) behave as on the Arduino. A board without the chip reports `flash_log.state` 1 (Missing) and retries the probe every 5 s; existing data is never auto-formatted (CLEAR_FLASH after STIME formats).

## Power modes and WAKE

`power/PowerManager.cpp` is generated from the Arduino `src/power/PowerManager.cpp`; only the include block, the two wake-pin constants, the PC13 check and the RS485 UART quiesce call differ. It runs on `platform/ArduinoCompat` (HAL implementations of the STM32duino calls it uses: GPIO, EXTI `attachInterrupt`, an `STM32RTC` subset with sub-seconds and the Alarm A callback, `BackupDomainAccess`). Profiles, selected exactly as on the Arduino with `APP_CONTROLLER_POWER_MODE` / `APP_LORA_POWER_MODE`:

| Profile | Settings | Behaviour |
|---|---|---|
| NORMAL (default) | `APP_COMPONENT_MODE_NORMAL` | always awake |
| LORA_WOR | controller `APP_COMPONENT_MODE_LORA_WOR`, LoRa `APP_COMPONENT_MODE_WAKE_ON_RADIO` | STM32 Stop with the E32 in Mode 2; wake on PA12 (UART RX, default) or PC13 (AUX), RTC heartbeat every 15 s for the IWDG; follows SRATE/STRAN |
| REMOTE_WAKE | `APP_COMPONENT_MODE_REMOTE_WAKE` | CPU Sleep between due work; WAKE leases |
| RTC_PERIODIC | `APP_COMPONENT_MODE_POWER_DOWN` (+ LoRa POWER_DOWN) | report, command window, STM32 Standby until the RTC alarm |
| RTC_QUEUED | `APP_COMPONENT_MODE_QUEUED` (+ LoRa POWER_DOWN) | as RTC_PERIODIC with a 20 s queued-command window |

The gateway that serves LORA_WOR nodes must be built with `APP_LORA_GATEWAY_WOR_TX 1` (Mode-1 wake probe before every command). WAKE (command 6) is accepted in REMOTE_WAKE, QUEUED and LORA_WOR, as on the Arduino, and acknowledged with `wake_command_ack`/`wake_request_id`; Status and Telemetry carry `power_mode`, `power_state` and `wake_remaining_seconds`. `main()` follows the Arduino setup order: a committed Standby request is entered in `powerManagerEarlyBoot()` before the IWDG is started.

Hardware notes (the same as the Arduino's POWER_DOWN guide): E32 M0/M1 need external pull-ups and RS485 DE a pull-down for the Standby profiles. Low-power profiles must be verified on the board (current draw, wake on a real WOR gateway, clock restore after Stop) before deployment; the host tests prove the power logic, not the analogue/HAL behaviour.

## Latching valve

`devices/ValveController` is generated from the Arduino driver (include block only) and runs on `platform/ArduinoCompat` (GPIO, a TIM10 `HardwareTimer` cutoff, the buffered EEPROM on `FlashEeprom`). VALVE (command 5, data 0 = close, 1 = open) commits `Unknown` before energizing, drives one bounded pulse with STBY high only during the pulse (TIM10 interrupt cutoff plus a foreground fallback), enforces the minimum switching interval, and persists the commanded state in the EEPROM image at 212 (byte-compatible with the Arduino). `node_status` is the commanded state, not position feedback. Defaults follow the Arduino (`APP_ENABLE_LATCHING_VALVE true`, 50 ms pulses, polarity confirmed); set the pulse lengths and `APP_VALVE_OPEN_AIN1_HIGH` from the valve datasheet before connecting a coil.

## Keeping in step with the Arduino firmware

`Tools/arduino_sync/sync_from_arduino.py` regenerates the modules that are derived from the Arduino sources (debug log, watchdog, reset counters and reset cause, Supmea accumulator, SPI-flash journal/archive, power manager, valve driver, the protobuf schema and nanopb files, the serial configuration console, gateway delivery phases and reply diagnostics). Each generator applies a short, asserted list of substitutions and stops if the Arduino source changed in a way it does not recognise. `--check` reports drift; the parity suite runs it.

## Direct-MQTT sensor node, ESP8266 and SIM800

Build the sensor node with `APP_UPLINK APP_UPLINK_MQTT_DIRECT` (the port's default stays `APP_UPLINK_LORA_TO_GATEWAY`; the Arduino defaults to MQTT_DIRECT) to report straight to the broker: Status on `wiot/<company>/<region>/<node>/status`, command replies and history on `/data`, commands from `/<node>/cmd` and `/broadcast`, client ID `wiot-<company>-<region>-<node>`. `comm/MqttNode` is the node half of the Arduino `MQTT.cpp` (same function names, reply queue ahead of Status, a pass that handled a command never sends Status, HISTORY_ACK routed to the journal). The modem is on USART6 (PA11/PA12): `USE_ESP8266` (default; PB7 EN, PB8 RST, 115200) or `USE_SIM800` (PB0 RST open drain, 9600, GPRS with `kApn`/`kNetworkUser`/`kNetworkPassword`). The same client serves the gateway, which can now also use SIM800.

`comm/EspAtMqttClient` replaces TinyGSM/PubSubClient with the port's own MQTT 3.1.1 client (QoS 0 publishes, clean session, 45 s keepalive, as PubSubClient; QoS 0 subscriptions on a node, QoS 1 on the gateway). SIM800 runs single-connection TCP with `AT+CIPHEAD=1`, so received data uses the ESP-AT `+IPD,<len>:` format; `+PDP: DEACT` and `CLOSED` trigger recovery. Network recovery is the Arduino `NetworkRetryPolicy`: every failed join counts, after `APP_NETWORK_RETRIES_PER_STAGE` (10) the modem is hardware-reset, after twice that the modem and the STM32 are reset; three broker failures refresh the network link. ESP8266 joins the configured Wi-Fi, then the fallback stored in the EEPROM image (address 0, Arduino-compatible record), then, once per boot, credentials typed on the debug console (saved only after a successful join; `APP_ENABLE_WIFI_CREDENTIAL_STORE`). RTC_PERIODIC/QUEUED put the ESP8266 into `AT+GSLP=0` deep sleep before Standby (`APP_WIFI_POWER_MODE APP_COMPONENT_MODE_POWER_DOWN`); SIM800 Standby profiles are refused at compile time, as on the Arduino (PWRKEY is not routed).

**ESP8266 gateway Wi-Fi.** The gateway joins as the Arduino `GatewayWifiLink` does: one short step per loop pass (modem reset 100 ms, boot 3 s, `ATE0`, `AT+CWMODE_CUR=1`, `AT+CIPMUX=0`, `AT+CWJAP_CUR`, with the `AT+CWMODE=1` / `AT+CWJAP=` forms when Non-OS AT 1.x refuses `_CUR`), so LoRa frames are received, acknowledged and granted while the modem boots, joins or is offline. It tries the serial-configured network, then the firmware one, then the saved fallback (no operator prompt on the gateway), 5 s apart, then waits 30 s and starts again. `WIFI DISCONNECT` closes the MQTT session and starts a new join. After `APP_NETWORK_RETRIES_PER_STAGE` failed joins only the modem is reset, never the STM32. TCP/MQTT start only once the access point is joined. The SIM800 gateway keeps the blocking join in `setup()`, as on the Arduino.

**Gateway MQTT over TLS.** `APP_MQTT_USE_TLS true` (gateway only, port 8883) uses the modem's own TLS:
- `APP_MQTT_TLS_ESP_LEGACY true` (ESP8266 Non-OS AT 1.7.x) sends `AT+CIPSSLSIZE=4096` and `AT+CIPSSLCCONF=2`;
- `false` (ESP-AT with per-link CA, common name and SNI) sends `AT+CIPSSLCCONF=2,0,0`, `AT+CIPSSLCCN` and `AT+CIPSSLCSNI` for the single link;
- SIM800 sends `AT+SSLOPT=0,0` and `AT+CIPSSL=1`.

The legacy ESP and SIM800 verify against a CA stored in the modem, so they connect only with `APP_MQTT_TLS_DEDICATED_CA_PROVISIONED true` (a trust root that issues certificates only for the WIOT broker). The broker must be a DNS name (no IP literal, at most 63 characters). Optional credentials `WIOT_MQTT_USERNAME`, `WIOT_MQTT_PASSWORD` and `WIOT_MQTT_CREDENTIAL_HOST` (private `AppSecrets.hpp` or build flags) are sent only to that host.

New settings do not require editing a private `AppConfig.cpp`: `kApn`, `kNetworkUser`, `kNetworkPassword` and `AppConfig::kSimResetPin` have weak defaults in `config/NetworkDefaults.cpp`; define them in `AppConfig.cpp` (see the example) to use a real APN.

## Debug levels, watchdog and command servicing

**Debug console (USART2).** `platform/DebugLog.hpp` is generated from the Arduino `DebugLog.h`, with the same settings: `APP_ENABLE_DEBUG` (default true) and `APP_DEBUG_LITE` (default false). FULL prints everything; LITE keeps only the structured one-line events (`APP_LOG_EVENT`/`EVENT_WARN`/`ERROR`: `[ms] LEVEL MODULE event key=value...`) and removes detailed prints and their arguments; `APP_ENABLE_DEBUG false` removes all console output. Modules and event text match the Arduino (BOOT, CMD, TLM, CODEC, LORA, GATEWAY, MQTT, SENSORS, TUF, SUPMEA, HNDA, SONDAS, RTC, BATTERY, FLASH, POWER, VALVE, WDT, RS485): 586 of the Arduino's 592 message strings are printed at the same level and place (the remaining differences are listed in `BENCH_TEST_CHECKLIST.md` §11), and Modbus error codes use the Arduino's ModbusMaster numbers (226 timeout). Sizes with the shipped node configuration: FULL 64.5 KB, LITE 49.3 KB, off 42.2 KB.

**Watchdog.** `platform/Watchdog.cpp` is generated from the Arduino source and runs on an STM32duino-compatible `IWatchdog` (same prescaler/reload calculation, IWDG frozen while the debugger halts the core). Settings as on the Arduino: `APP_ENABLE_HARDWARE_WATCHDOG` (1), `APP_WATCHDOG_TIMEOUT_US` (30 s, 1-32 s), `APP_WATCHDOG_SELF_TEST_MODE` (disabled / after setup / main loop). Every long operation marks its `WatchdogStage` in a `.noinit` record that survives the reset, so the boot report names the stage that hung ("Last watchdog stage: LoRa ACK wait"). `forceHardwareWatchdogReset()` shortens the running IWDG to 250 ms so a deliberate recovery reset is counted as a watchdog reset, as on the Arduino. A LORA_WOR build whose RTC heartbeat is not shorter than the IWDG timeout fails to compile.

**Commands during Modbus waits.** RS485 now uses an interrupt-buffered UART and the Arduino 4 ms silent interval. While a Modbus reply is awaited, the sensor node services LoRa/MQTT commands at most every 100 ms (watchdog servicing paused, so a hang in that path is still caught), as the Arduino `setRs485CommandService` does.

**Other Arduino settings now honoured:** `APP_ENABLE_BATTERY_MONITOR` and `APP_BATTERY_DIVIDER_HIGH_OHMS` / `_LOW_OHMS` / `APP_BATTERY_ADC_REFERENCE_VOLTS` / `APP_BATTERY_CALIBRATION_FACTOR`, `APP_FLASH_SPI_HZ`, `APP_LORA_NETWORK_ID`, `APP_LORA_MODULE_SUPPORTS_AS32_V3_RSSI`.

## Serial configuration console

`APP_ENABLE_SERIAL_CONFIG` (default true) adds the Arduino commissioning console on the debug UART (USART2), independent of the debug level. `config/RuntimeConfig` and `config/SerialConfig` are generated from the Arduino sources. Type `config` and Enter during the 2.5 s window after a cold boot (no window after a Standby wake) or later from the main loop. The menu takes an option number, `show`, `defaults`, `save` or `cancel`, and closes after 180 s without input. Saved settings live in the EEPROM image at address 256 (magic, version, CRC-32) and replace the compile-time values at run time: Wi-Fi, APN, broker and port, company and region (the MQTT topics and client ID follow), node, gateway and LoRa network IDs, rates, sleep and flash retention, power mode, command replies, sensors and their Modbus addresses, gateway WOR and heartbeat. `WIOT_ACTIVE_VALUE()` / `WIOT_ACTIVE_TOPIC()` select the run-time or the compile-time value. `save` verifies the record and restarts.

## Arduino feature parity

Every feature of `Node/IoT_Node_Encrypted` is present in this port, including the Arduino updates of 22-27 November 2026: single-frame LoRa uplink, coordinated grants, the gateway ↔ server delivery contract, gateway TLS, the serial configuration console, reply diagnostics, the configured Supmea flow unit and the cooperative gateway Wi-Fi join. The remaining differences are implementation, not behaviour: the MQTT client is the port's own (no TinyGSM/PubSubClient, one TCP link with `AT+CIPMUX=0` where the Arduino gateway uses link 0 of `CIPMUX=1`), and the HAL replaces the STM32duino core.

## CubeMX (`WIOT_STM32F401RC.ioc`)

The `.ioc` describes the real hardware: 25 MHz HSE with PLL 25/336/4 (84 MHz), LSI RTC, IWDG, SPI1 with PA4 CS#, TIM10, ADC1 on PA0, USART1/2/6 with pull-ups, and every GPIO the code drives under the names it uses (`FLASH_CS`, `VALVE_STBY`, `ESP_EN`, `SIM_RST`, `LORA_AUX`, ...). `ProjectManager.NoMain=true`: `main()`, `SystemClock_Config()` and the `MX_*_Init()` functions are the port's own in `main.cpp`. The files CubeMX writes (`main.h`, `stm32f4xx_it.c/.h`, `stm32f4xx_hal_msp.c`, `stm32f4xx_hal_conf.h`) follow the CubeMX template, and the port's additions are inside USER CODE blocks, so a regeneration keeps them. The EXTI, TIM10 and RTC-alarm interrupt handlers live in `platform/ArduinoCompat.cpp` and are deliberately not enabled in the `.ioc` NVIC list.

The `.ioc` was edited by hand (no CubeMX is installed on the build PC). Before the first regeneration: open it once in STM32CubeMX 6.16.1, check the pinout and clock tree, keep `Core/` backed up (`BackupPrevious` is on), and after generating:
- delete a generated `Core/Src/main.c` if one appears (`main.cpp` owns `main()` and the handles);
- review the `HAL_*_MspDeInit()` functions CubeMX adds (the port calls `HAL_UART_DeInit()` before Stop);
- rebuild and rerun `Tests/host_parity/run_all.ps1`. The port's modem client follows the Arduino's retry and watchdog timing: SIM800 makes up to five registration/GPRS attempts in one call, 5 s apart (`GPRS connection failed after retries!`), and checks registration and GPRS before every MQTT reconnect; ESP8266 rejoins Wi-Fi at once after three broker failures. AT waits never feed the IWDG; the watchdog is serviced only at the Arduino checkpoints (modem init, registration, the whole GPRS attach, each Wi-Fi join, MQTT connect, each subscribe, publish, MQTT service, power transition), so a modem operation that blocks longer than 30 s resets the STM32 with its stage recorded, as a TinyGSM call does on the Arduino.

## Verification

See `VALIDATION.md` and `Tests/host_parity/README.md`. The host parity suite (`Tests/host_parity/run_all.ps1`, 20 suites) checks this port against the Arduino reference and the server without hardware; for the ported features it runs the Arduino repository's own host tests against the port's sources and compares persisted flash/EEPROM state byte for byte. On-hardware bench acceptance is still required, in particular for the low-power profiles and the valve coil; `BENCH_TEST_CHECKLIST.md` lists the steps and the port's expected console output.
