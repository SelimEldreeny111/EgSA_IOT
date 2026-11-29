# Port validation record

## 27 November 2026 - Arduino updates of 22-27 November ported

Ported from `Node/IoT_Node_Encrypted`, in stages, each built and checked on the host before the next:
- **LoRa protocol** (`radio/LoraLink`, `radio/AS32_Config`). Ported:
  - the single-frame `TransportUplink` (0xF2, up to 240 B, ACK index 0xFF);
  - coordinated `UplinkGrant` (type 7) with the roster and the 2.5 s grant window;
  - the re-ACK of already-delivered uplinks;
  - the AUX wait that keeps ESP-AT receive moving.

  `app/Application.cpp` sends Status, history and command-reply retries only inside a grant, and ignores broadcasts in coordinated mode.
- **Gateway ↔ server contract.** New `comm/GatewayMqtt` (the gateway half of the Arduino `MQTT.cpp`) and a rewritten `app/GatewayApp.cpp`: uplinks held until the server receipt, the radio scheduler, and the heartbeat. `comm/EspAtMqttClient` gained:
  - QoS 1 subscriptions with a SUBACK check;
  - deferred PUBACKs;
  - dropping of retained messages;
  - receive-only intake during radio windows;
  - modem recovery after receive faults.
- **Gateway MQTT over TLS:** ESP8266 legacy, ESP-AT and SIM800 trust setups, port 8883, broker-name and credential-host checks.
- **Serial configuration console:** `config/RuntimeConfig` and `config/SerialConfig`, generated. Run-time values are used in `main.cpp`, the application and MQTT.
- **Diagnostics:**
  - `comm/ReplyDiagnostics` (generated);
  - command receive and reject events;
  - the Modbus receive dump (`APP_DEBUG_RS485_RX`).
- **Supmea:**
  - the configured flow unit `APP_SUPMEA_FLOW_UNIT_CODE`;
  - a 4-register live read;
  - alarm flags no longer reported.
- **Cooperative ESP8266 gateway Wi-Fi join** (the Arduino `GatewayWifiLink`): `setup()` no longer waits for the modem, and LoRa is served while the ESP boots, joins or is offline. After repeated failures only the modem is reset.
- **Sync tool:** `gen_config.py`, `gen_proto.py` and `gen_comm.py` added; `gen_power.py` and `gen_storage.py` updated; `--check` passes.

Two defects found by the new gateway test, both fixed in `comm/EspAtMqttClient.cpp`:
1. **Buffer underflow (introduced by this port).** When a packet handler closed the session (refused SUBACK, PUBACK backlog, bad PUBLISH header), `parseMqttPackets()` moved `mqttRxLength_ - packetLength` bytes after `mqttRxLength_` had been cleared to 0. That underflow crashed the host test and would corrupt RAM on the target. Parsing now stops once the session is closed.
2. **Healthy sessions dropped (present since the first port, also on the direct-MQTT node).** A PINGRESP that arrived while `sendTcp()` was still waiting for the PINGREQ's `SEND OK` was parsed first. The ping was then marked outstanding, so the session was dropped 45 s later. The ping is now marked before the write; on the emulator this removed 4 needless reconnects in under 4 minutes of inbound-only traffic.

Host parity suite (run on a copy with the four bench lines of `AppConfig.hpp` reverted, `APP_ENABLE_SERIAL_CONFIG=0`): 20 suites (was 14), 639 PASS, 0 FAIL, exit code 0. Changes:
- **Gateway test:** rewritten for the contract and built 5 ways (legacy and coordinated LoRa, three TLS setups): 43, 45, 9, 9 and 1 checks.
- **LoRa co-simulation:** run in both LoRa modes. It covers the 219/220-byte single-frame boundary, grants in both directions and a lost ACK: 20 and 18 checks per mode.
- **Supmea:**
  - two new build variants (L/h and kg/h);
  - two expectations updated to the Arduino's new behaviour (configured unit, no alarm read);
  - the reference shim gained `configureRs485Modbus` and `kSupmeaFlowUnitCode`.
- **Build lists:** `ReplyDiagnostics.cpp` is linked wherever `PacketCodec.cpp` is.

Builds with CMake + arm-none-eabi and the `*.example` config, 0 project warnings (the 4 per build are in `Drivers/` and `Middlewares/`):

| Variant | Flash | Static RAM |
|---|---|---|
| LoRa node | 95,104 B | 36,856 B |
| Direct-MQTT node, ESP8266 | 93,012 B | 33,368 B |
| Direct-MQTT node, SIM800 | 85,312 B | 33,320 B |
| Gateway, ESP8266 | 63,072 B | 48,376 B |
| Gateway, SIM800 | 62,084 B | 48,248 B |
| Gateway TLS, legacy ESP8266 | 63,432 B | 48,376 B |
| Gateway TLS, ESP-AT | 63,520 B | 48,376 B |
| Gateway TLS, SIM800 | 62,448 B | 48,248 B |

STM32CubeIDE 1.18.1 headless, `*.example` config:
- With the repository `AppConfig.hpp` as it is (bench values), `LoRaGateway` builds with 0 errors and 0 warnings (62,732 B text). `SensorNode` and `SensorNode2` stop on `#error "APP_LORA_GATEWAY_WOR_TX is only valid on a LoRa gateway build"`, because the bench file sets `APP_LORA_GATEWAY_WOR_TX 1`. The Arduino has the same guard; set it to 0 for node builds.
- With the four sensor-node lines restored (scratch copy), all three configurations build with 0 errors and 0 warnings: `SensorNode` and `SensorNode2` 94,188 B text, `LoRaGateway` 62,732 B.

Not verified: nothing has run on hardware yet. Server compatibility is also open: the server in this repository (`WIOT-Server-Web v1.31`) has no `Gateway_Status` or `Gateway_Delivery` messages, so it sends no receipts. With it, the gateway republishes each correlated reply every 3 s until its 5-minute expiry; the Arduino gateway does the same.

Pre-change files:
- `backups/before_arduino_parity_20261127/`: sources and tests before the port;
- `backups/parity_tests_20261127/`: before the two client fixes and the test changes;
- `backups/coop_wifi_join_20261127/`: before the cooperative join;
- `backups/parity_docs_20261127/`: documentation.

## 25 November 2026 - test bench with two LoRa nodes and a Wi-Fi gateway

- New CubeIDE build configuration `SensorNode2`: a copy of `SensorNode` with `APP_NODE_ID=2` added to the C and C++ symbols, output `SensorNode2/WIOT_SensorNode2.elf`. CMake has the matching `WIOT_SensorNode2` target (`add_wiot_firmware()` now passes extra arguments on as compile definitions).
- `TESTBENCH_2_LORA_NODES_1_WIFI_GATEWAY.md` lists the private settings, the settings that must match on every board and on the server, the wiring, the bring-up order and the two-node tests.

Pre-change files: `backups/testbench_2nodes_gateway_20261125/`.

Builds (STM32CubeIDE 1.18.1 headless, `*.example` config), 0 errors and 0 warnings: SensorNode 66,016 B, SensorNode2 66,028 B, LoRaGateway 45,120 B (text). The CMake `WIOT_SensorNode2` target also builds. The host parity suite passed before this change (14 suites, 400 PASS, 0 FAIL); no source file changed.

## 22 November 2026 - CubeMX file and unused CMSIS pack (audit F-24, F-26)

- **F-26:** `WIOT_STM32F401RC.ioc` now describes the real hardware:
  - 25 MHz HSE with PLL 25/336/4/7 (84 MHz) and the LSI RTC;
  - IWDG, SPI1 with PA4 CS#, and TIM10;
  - every GPIO the code drives, under the code's names, plus UART pull-ups;
  - `BackupPrevious` on.

  `main.h`, `stm32f4xx_it.c/.h` and `stm32f4xx_hal_msp.c` were rewritten in the CubeMX template. The port's code sits in USER CODE blocks: fault handlers reset, the SysTick HAL callback, NVIC priority group 4, and the HAL handle and start-up declarations. The EXTI, TIM10 and RTC-alarm handlers stay in `ArduinoCompat.cpp` and are left out of the `.ioc` NVIC list, so CubeMX cannot generate duplicates. No STM32CubeMX is installed on this PC, so the `.ioc` has not been opened in CubeMX yet; `README.md` ("CubeMX") lists the checks to make before and after the first regeneration.
- **F-24:** the CMSIS 5.9.0 pack (49 MB: `Core`, `Core_A`, `DAP`, `DSP`, `Device`, `Include`, `NN`, `RTOS`, `RTOS2`, `ARM.CMSIS.pdsc`, `LICENSE.txt`) was confirmed unreferenced by `.cproject`, `CMakeLists.txt` and the repository scripts. It was moved, not deleted, to `backups/cmsis_5.9.0_pack_from_WIOT_STM32CubeIDE_Drivers_20261122/`, which has a restore note. `Drivers/` now holds only `CMSIS` and `STM32F4xx_HAL_Driver`.
- **Audit:** rows F-10, F-13, F-20, F-24 and F-26 are updated; no audit finding is open.

Pre-change files: `backups/cubemx_safe_20261122/`.

Builds, 0 errors and 0 warnings in all nine: node FULL 66,016 B, LITE 49,412 B, debug off 42,296 B, LORA_WOR 72,616 B, direct MQTT ESP8266 68,612 B / SIM800 66,192 B, all sensors debug off 48,660 B; gateway 45,120 B / 30,384 B (+8 to +24 B from the template's unreachable loops after the fault-handler resets).

Host parity suite: 14 suites, exit code 0, no FAIL line.

## 20 November 2026 - modem retry and watchdog timing matched to the Arduino

The port's modem client now follows the Arduino `connectNetwork()`/`ensureMqttConnection()` timing:
- SIM800 makes up to 5 registration/GPRS attempts in one call, 5 s apart, every failure counted, then logs `GPRS connection failed after retries!`. A stage-1 modem reset inside the loop re-initialises the modem, as the Arduino `modem.init()` does.
- Before every MQTT reconnect a SIM800 node checks registration (`AT+CREG?`) and GPRS (`AT+CGATT?`, `AT+CIFSR`) and rejoins if either is down. The 3-broker-failure Wi-Fi rejoin is ESP8266-only and now rejoins in the same call, as on the Arduino.
- AT waits no longer feed the IWDG. The watchdog is serviced only at the Arduino checkpoints: modem init, SIM800 registration, the whole GPRS attach (one window, as TinyGSM `gprsConnect()`), each Wi-Fi join, MQTT connect (TCP + CONNECT + CONNACK), each subscribe, publish, MQTT service and power transition. A modem operation that blocks longer than 30 s therefore resets the STM32 with its stage recorded, as a TinyGSM call does on the Arduino.

Pre-change sources: `backups/modem_timing/` (`GatewayApp.cpp` before this step: `backups/log_parity/` plus the log changes recorded below).

Builds, 0 errors and 0 warnings in all nine: node FULL 66,000 B, LITE 49,392 B, debug off 42,276 B, LORA_WOR 72,592 B, direct MQTT ESP8266 68,596 B / SIM800 66,176 B, all sensors debug off 48,640 B; gateway 45,112 B / 30,376 B.

Host parity suite: 14 suites, exit code 0. New checks in the direct-MQTT node test, timed in simulated time by the fake IWDG:
- Healthy bring-up keeps the longest unserviced window at 2,010 ms (ESP8266, including the 2 s AT+GMR query) and 250 ms (SIM800).
- A SIM800 that never answers `AT+CIICR` goes 85,000 ms without a refresh in the "SIM800 GPRS attach" stage, so the board would reset there.
- The 5 attach attempts and the final log line are made, and the node recovers when the modem answers again.

The node test now has 18 checks for ESP8266 and 16 for SIM800. Console messages: 586 of 592; the remaining 6 belong to the Arduino's never-called `checkNetworkStatus()`.

## 20 November 2026 - Arduino console messages, and the differences found with them

A string-by-string comparison of every `APP_DEBUG_*`/`APP_LOG_*` literal showed 147 of the Arduino's 592 console messages missing from the port. 140 were added at the same debug level and place (STIME confirmation, `sample_begin`/`sample_complete`, LoRa `tx_begin`/`tx_fragment`/`tx_retry`/`tx_complete`/`rx_complete`, the Arduino banner and RS485 sensor block, TUF/HNDA/Sondas/Supmea reading and probe lines, command handler lines, codec errors, network recovery, Wi-Fi priority, MQTT callback and PubSubClient-style state lines, AT+GMR query, gateway heartbeat). 585 of 592 now match; the other 7 are the Arduino's never-called `checkNetworkStatus()` and the SIM800 5-attempt loop (below). Modbus error codes are logged with the Arduino's ModbusMaster numbers. Pre-change sources: `backups/log_parity/`.

Behaviour differences found and fixed on the way:
- Network recovery stage 2 used `NVIC_SystemReset()`; it now uses `forceHardwareWatchdogReset()` as the Arduino does, so the reset is counted as a WDT reset with the "deliberate recovery reset" stage.
- LoRa transmit now services the watchdog at the Arduino's checkpoints (AUX ready, UART written, TX complete, every fragment attempt) and marks the LoRa transmit stage per wire frame.
- TUF reading stops after a failed or invalid live read, as on the Arduino (an unplugged meter now costs one retried request per cycle, not four).
- The command decoder rejects an empty message body and splits its length checks as the Arduino does.
- Gateway heartbeat and verbose MQTT logs are FULL-debug only (Arduino `kEnableGatewayHeartbeatLogs`/`kEnableVerboseMqttLogs`); stage marks added for GSM registration, GPRS attach, Wi-Fi join, MQTT status/connect; valve initialised in the Arduino setup order.

Still different at that point: SIM800 retries and the modem watchdog windows; both were matched afterwards (entry above).

Builds (STM32CubeIDE 1.18.1 headless, `*.example` config), 0 errors and 0 warnings in all nine:

| Configuration | text |
|---|---|
| SensorNode, shipped defaults (FULL debug) | 66,000 B |
| SensorNode, `APP_DEBUG_LITE true` | 49,392 B |
| SensorNode, `APP_ENABLE_DEBUG false` | 42,276 B |
| SensorNode, LORA_WOR | 72,592 B |
| SensorNode, direct MQTT, ESP8266 / SIM800 | 68,556 B / 65,940 B |
| SensorNode, all four sensors, debug off | 48,640 B |
| LoRaGateway, FULL / debug off | 45,064 B / 30,308 B |

Host parity suite: 14 suites, exit code 0, no FAIL line (end to end 33/33, counter commands 12/12, Supmea and journal images identical, power 99/99 + 2/2, valve 14/14, MQTT node 17 + 12, gateway 16/16, co-simulations 10/10 twice). The Supmea test harness gained a `initFlowMeter()` stub because the port's flow-meter manager now probes the TUF as the Arduino's does.


## 20 November 2026 - debug levels, watchdog, Modbus-wait commands (Arduino parity complete)

Ported: `platform/DebugLog.hpp` (FULL/LITE/off), `platform/Watchdog.cpp`, `WatchdogResetCounter`, `PowerResetCounter` and `ResetCause`, all generated from the Arduino sources by `Tools/arduino_sync/gen_platform.py` (they replace the port's own `ResetCounters` module). 554 console prints now go through the Arduino debug macros with the Arduino module tags, and the Arduino structured events were added with the same text. Also ported: the Arduino `WatchdogStage` marks on every long operation (`.noinit` crash-stage record), the watchdog self-test and the 250 ms deliberate reset, the interrupt-buffered RS485 UART with command servicing during Modbus waits, and the `APP_ENABLE_BATTERY_MONITOR`/`APP_BATTERY_*`, `APP_FLASH_SPI_HZ`, `APP_LORA_NETWORK_ID` and `APP_LORA_MODULE_SUPPORTS_AS32_V3_RSSI` settings. Pre-change sources: `backups/feature_port_step7/`.

Builds (STM32CubeIDE 1.18.1 headless, `*.example` config), 0 errors and 0 warnings:

| Configuration | text |
|---|---|
| SensorNode, shipped defaults (FULL debug) | 64,488 B |
| SensorNode, `APP_DEBUG_LITE true` | 49,296 B |
| SensorNode, `APP_ENABLE_DEBUG false` | 42,192 B |
| SensorNode, LORA_WOR | 71,080 B |
| SensorNode, direct MQTT + SIM800 | 62,940 B |
| LoRaGateway, FULL / debug off | 42,744 B / 29,956 B |

Host parity suite: 14 suites, exit code 0. The reset-counter suite now boots the port through its generated `captureHardwareResetCause()`/`initializeHardwareWatchdog()` (faked RCC/PWR flags and IWDG): byte-identical EEPROM images against the unmodified Arduino counters in every scenario and firmware order, identical classification of all 256 reset-flag/Standby combinations, IWDG armed and reset flags cleared. Counter commands 12/12 (now also checking the `ResetCounterStorage` stage). The power and valve tests compile both sides against the Arduino's own `DebugLog.h`.

Bench items added: IWDG timeout and the crash-stage report after a real hang (`APP_WATCHDOG_SELF_TEST_MODE` 1 and 2), the console output in LITE, LoRa/MQTT command handling while a Modbus meter is slow to answer. All bench items are collected in `BENCH_TEST_CHECKLIST.md`.

Correction: a later string-by-string comparison found that 147 of the Arduino's 592 console message strings have no matching text in the port. Among them are the STIME confirmation lines, the `sample_begin`/`sample_complete` events and the LoRa `tx_*`/`rx_complete` events. They were added afterwards; see the entry above.


## 20 November 2026 - direct MQTT, SIM800, Wi-Fi fallback

Ported: the direct-MQTT sensor node (`APP_UPLINK_MQTT_DIRECT`), SIM800L support for the node and the gateway, the Arduino two-stage network retry policy, and the Wi-Fi fallback store with console provisioning. Pre-change sources: `backups/feature_port_step6/`. Builds (0 errors, 0 warnings): SensorNode LoRa default 59,076 B text; direct-MQTT ESP8266 59,004 B; direct-MQTT SIM800 57,620 B; with RTC_PERIODIC 63,184 B, REMOTE_WAKE 60,304 B, SIM800 + REMOTE_WAKE + all sensors 66,040 B; LoRaGateway ESP8266 37,568 B, SIM800 36,232 B. Host parity suite: 14 suites, exit code 0. New: direct-MQTT node against an ESP-AT emulator (17/17) and a SIM800 emulator (12/12), every published frame decoded and accepted by the server's own `parse_topic`, AES envelope, protobuf and `validate_message`; gateway 16/16 after the client rework. Bench items added: Wi-Fi/GPRS join on the real modems, SIM800 APN and registration times, ESP8266 deep sleep and wake.


## 20 November 2026 - feature ports

Ported from the Arduino reference: STM32duino-compatible EEPROM emulation and persistent IWDG/power-reset counters (commands 7/8); Supmea SUP-FMC240 with RTC calendar consumption; S25FL064L SPI-flash journal, stored Status and history download (commands 9-14) with the Arduino one-sensor-per-pass loop; all power profiles and WAKE (command 6) plus the gateway WOR transmit path; the TB6612FNG latching valve (command 5). Pre-change sources are in `backups/feature_port_step1/` .. `feature_port_step5/`.

Build (STM32CubeIDE 1.18.1 headless, `*.example` config), 0 errors and 0 warnings in every configuration:

| Configuration | text | data | bss |
|---|---|---|---|
| SensorNode, shipped defaults (TUF, journal, valve, NORMAL) | 59,076 B | 904 B | 32,816 B |
| SensorNode, TUF+Supmea+HNDA+Sondas, LORA_WOR | 72,732 B | 904 B | 32,928 B |
| SensorNode, LORA_WOR AUX / REMOTE_WAKE / RTC_PERIODIC / RTC_QUEUED | 58.5-63.8 KB | | |
| LoRaGateway (and with `APP_LORA_GATEWAY_WOR_TX`) | 35,536 B / 35,788 B | 156 B | 32,332 B |

The linker script limits the program to 128 KB (flash sectors 0-4); sector 5 holds the EEPROM image.

Host parity suite (`Tests/host_parity/run_all.ps1`), 12 suites, exit code 0:

| Suite | Result |
|---|---|
| Port -> server end to end | 33/33 |
| RTC calendar round trip 2000-2099 | pass |
| Reset counters, Arduino vs port on one EEPROM image (9 scenarios x 4 firmware orders, byte-identical images) + reset-cause classification (256 cases) | pass |
| Counter commands 7/8 on the port's real CommandHandler | 11/11 |
| Supmea + calendar, unmodified Arduino sources vs port (4 build variants, bit-identical metrics and persisted state; 1.37 M calendar epochs per variant) | pass |
| SPI-flash journal: Arduino `archive_test.cpp` scenarios on both firmwares (8 MB flash digest identical) + Arduino `journal_test.cpp` on the port | 10/10 + pass |
| Power manager: Arduino `wor_stop` and `remote_wake` tests on the Arduino and on the port `PowerManager.cpp` | 99/99 WOR scenarios, 2/2 remote-wake suites, on both |
| Generated modules in sync with the Arduino sources | pass |
| Latching valve: Arduino `valve_test.cpp` on both drivers | 14/14 on both |
| Gateway against an ESP-AT emulator | 16/16 |
| LoRa co-simulations, both directions | 10/10, 10/10 |

Still to verify on the board: STM32 Stop/Standby entry and wake (current draw, EXTI on PA12/PC13, RTC Alarm A, clock restore after Stop, IWDG heartbeat), the S25FL064L on SPI1, the TB6612FNG pulse and coil, the Supmea meter on RS485, flash sector-5 commits (timing and endurance), plus the items listed below for the parity fixes.


## 20 November 2026 – parity fixes

Changes against the 19 November audit (`Documentation/Validation/CUBEIDE_PORT_AUDIT_20261119.md`); the pre-change sources are in `backups/before_cubeide_parity_fixes_20261120/`.

Build: STM32CubeIDE 1.18.1 headless, GNU Tools for STM32 14.3.rel1, `STM32F401RCTx`, with the `*.example` config files:

| Configuration | Result | text | data | bss |
|---|---|---|---|---|
| SensorNode | 0 errors, 0 warnings | 41,668 B | 180 B | 21,768 B |
| LoRaGateway | 0 errors, 0 warnings | 33,368 B | 92 B | 24,044 B |

Host parity suite (`Tests/host_parity/run_all.ps1`), exit code 0:

| Suite | Result |
|---|---|
| Port → server end to end (server's own decrypt, protobuf, `validate_message`, `flow_schema`, topic parsing) | 32/32 |
| RTC calendar round trip 2000–2099 (HAL v1.8.5 BCD emulation) | pass |
| Gateway against an ESP-AT emulator | 16/16 |
| LoRa co-simulation, Arduino gateway ↔ CubeIDE node | 10/10 |
| LoRa co-simulation, Arduino node ↔ CubeIDE gateway (including 257–640-byte messages) | 10/10 |

The suite is host-side only. The following still require an on-hardware bench test with the real board, RS485 sensors, E32 modules, ESP8266, broker and server: the 25 MHz HSE start-up, IWDG timing, ESP8266 enable/reset wiring on PB7/PB8, Modbus timing with the real meters, and the LoRa radios.

## 1 October 2026 – initial port (superseded)

The initial record claimed the schema was "byte-identical to the current Arduino project schema"; that hash (`1173A6FB…4C14`) was the port's own v1 schema, not the current one, and the port did not follow the current topic or command contracts. See the audit for details.
