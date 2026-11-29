# WIOT STM32CubeIDE port – audit against the Arduino reference

Date: 19 November 2026
Subject: `WIOT_STM32CubeIDE` (native HAL port, SensorNode and LoRaGateway configurations)
Reference: `Node/IoT_Node_Encrypted` (STM32duino firmware, tested on hardware)
Server checked: `Server/WIOT-Server-Web v1.31 - Fixed Sensor Readings in Dashboard`

Nothing was flashed to hardware and no project source was modified. Every test ran on the PC against the real source files of both firmwares (in a scratch copy) and against the server's own Python modules.

## 1. Verdict

**The CubeIDE port does not yet behave like the Arduino firmware.** It is a clean native rewrite of the **1 October 2026** Arduino baseline (every file in the port is dated 1 October). Since then the Arduino firmware has gained regional MQTT topics, a new protobuf schema, command acknowledgements, a watchdog, power modes, SPI-flash logging, the latching valve and the Supmea meter. The port has none of them.

What is genuinely equivalent, and proven by tests:

- The encryption envelope `[0x01][IV][AES-128-CBC(PKCS#7(protobuf))]` – byte-identical ciphertext to the Arduino's AESLib path for 17 payload lengths, NIST CBC vector passes, and the server decrypts and validates the port's messages.
- The LoRa link layer – frame header, CRC-16, fragmentation, fragment ACKs and timings are byte-identical; a CubeIDE node and an Arduino gateway exchange Status and commands correctly in a co-simulation of both real `LoraLink.cpp` files.
- Modbus framing and timing, and the TUF, HNDA and Sondas register maps, word orders and scaling; the battery formula; RTC clock source and epoch conversion (109,575 + 35,062 round-trip samples, 2000–2099).

What prevents it from working like the Arduino today (details in section 4):

1. **Its gateway cannot talk to the current server.** Topics are hard-coded to the retired `…/Status`, `…/Telemetry`, `…/CMD` layout; the server only uses `wiot/{company}/{region}/{node}/status|data|cmd`. No uplink reaches the server and no per-node command reaches a node.
2. **No watchdog, and every fault path is a permanent hang.** Unattended nodes and gateways cannot recover without a site visit.
3. **The PLL is configured outside the F401's limits** (PLLN 84, VCO 168 MHz; the F401 needs PLLN ≥ 192 and VCO ≥ 192 MHz), and the board's 25 MHz crystal is not used.
4. **Data integrity:** fabricated flow values (1.2 m³/h, 0.8 m/s, 10/200/1500 m³) in every message when no flow meter is enabled (the default); a failed TUF read is stored by the server as a valid zero reading that overwrites day/month/year consumption; a NaN register makes the server drop the whole message.
5. **No command acknowledgements:** every command to a CubeIDE node ends as `outcome_unknown` on the server; VALVE and commands 6–14 are silently ignored.
6. **The debug console prints no numbers** (newlib-nano has no `%ll`), so bench testing from logs is impossible as built.

## 2. How the system fits together

WIOT is a field-telemetry system on an STM32F401 board. One source tree builds two roles:

- **Sensor node** – polls RS485/Modbus instruments (TUF and Supmea flow meters, HNDA soil temperature/moisture, Sondas soil temperature/moisture/EC) and a battery ADC on PA0, then sends an encrypted **Status** periodically and a **Telemetry** in reply to commands. The uplink is LoRa (E32/AS32 on USART6, PA11/PA12) to a gateway, or – Arduino only – direct MQTT through an ESP8266 or SIM800.
- **LoRa gateway** – receives LoRa frames (USART1, PA9/PA10), publishes the still-encrypted payload to MQTT through an ESP8266 on USART6 at 115,200 baud, and forwards MQTT commands back over LoRa.

| Layer | Contract every part must honour |
|---|---|
| Envelope | `[0x01][16-byte IV][AES-128-CBC(PKCS#7(nanopb))]`, shared 16-byte key |
| Schema | `sensor.proto`. Server and Arduino share the current schema (SHA-256 `5d79…a728`). The port still carries the 1 October v1 schema (`1173…4c14`, identical to the ESP32 port). |
| LoRa link | `EG` magic, version 1, network `0x4547`, type, 16-bit source, 16-bit length, CRC-16/CCITT; physical frames ≤ 48 bytes; larger messages split into 27-byte fragments with a 9-byte fragment header; node uplinks need a per-fragment ACK from gateway id 0 |
| MQTT topics (server, case-sensitive) | uplink `wiot/{company}/{region}/{node}/status` and `…/data`; downlink `wiot/{company}/{region}/{node}/cmd` and `wiot/{company}/{region}/broadcast` |
| Commands | `CMD_Message{node_id, cmd_id, cmd_data, request_id}`, ids 1–14; the server waits 30 s for a Telemetry carrying `command_ack_request_id` |

The Arduino firmware (~13,400 lines) adds an IWDG watchdog with persistent reset counters, five power profiles (NORMAL, RTC periodic Standby, REMOTE_WAKE, LoRa wake-on-radio Stop, RTC queued), an S25FL064L SPI-flash journal with history download, a latching valve driver, Supmea consumption accounting with Cairo calendar periods, command ACK replies with a replay cache, staged network recovery, SIM800 support, and LITE/FULL debug levels.

The CubeIDE port (~5,000 application lines) has a LoRa node with TUF, HNDA and Sondas, and an ESP-AT gateway with a hand-written MQTT 3.1.1 client. Its architecture is clean: a `Platform` layer (`Stm32Platform.*`: interrupt-driven UART rings, `Print`, millis/delay/GPIO) under device drivers, radio, comm and app layers.

## 3. How it was tested

| # | Test | Method | Result |
|---|---|---|---|
| T1 | Build as shipped | STM32CubeIDE 1.18.1 headless build | **FAIL** – `PacketCodec.cpp:5: fatal error: config/AppSecrets.hpp` (the private files are git-ignored; only `*.example` exist) |
| T2 | Build with example config | headless clean build, both configurations | **PASS** – 0 errors, 0 warnings. SensorNode text 38,844 B (identical to `VALIDATION.md`), LoRaGateway 25,200 B |
| T3 | Reference build | `arduino-cli`, STM32 core 2.12.0, BLACKPILL_F401CC, LoRa node and Wi-Fi gateway | **PASS** – node 94,004 B flash / 34,588 B RAM, gateway 60,800 B / 30,432 B |
| T4 | Reference regression suites | Arduino `tests/*/run_tests.ps1` and `debug_logging/run_tests.py` | 9/10 suites pass. `valve` fails only because the working `AppConfig.h` holds bench-commissioned 50 ms pulses while that test asserts factory zeros. |
| T5 | Debug printing | disassembly of the linked `WIOT_SensorNode.elf` | **FAIL** – see F-06 |
| T6 | Port → server end to end | port's real `PacketCodec`, `TelemetryPayload`, `CommandHandler`, `AppState`, `Rtc`, `BatteryMonitor`, AES and nanopb compiled on the PC with a faked HAL; frames decoded by the server's own `mqtt_impl`, `messages_pb2`, `input_validation`, `flow_schema` | 17/28 checks pass |
| T7 | LoRa co-simulation | the real Arduino `src/radio/LoraLink.cpp` and the real CubeIDE `Core/Src/radio/LoraLink.cpp` compiled into one process, exchanging bytes through simulated E32 UARTs | Arduino gateway ↔ CubeIDE node 9/10; Arduino node ↔ CubeIDE gateway 5/10 |
| T8 | Gateway MQTT path | port's real `GatewayApp.cpp` + `EspAtMqttClient.cpp` against a scripted ESP-AT (ESP8266) emulator | 6/13 – connection logic works, topic contract and keepalive fail |
| T9 | RTC conversion | port's `Rtc.cpp` against an emulation of HAL v1.8.5 RTC BCD handling | 35,062/35,062 round trips pass; out-of-range STIME corrupts the clock |
| R | Code review | six independent subsystem reviews of both firmwares and the server (LoRa, codec/commands, gateway/MQTT, sensors/RTC, platform/build, server), each finding then checked by two independent verifiers (code-truth and field-impact) | 84 findings; none refuted by both verifiers; 3 disputed – PLAT-08 kept (resolved from ST's device header, see F-03), PLAT-15 and PLAT-16 dropped (no reachable failure); the field-impact verifier lowered several severities |
| C | Completeness check | areas outside the six reviews: FPU enable, vector table, brown-out configuration, ESP-AT join command | no new findings – `SystemInit` enables the FPU for the hard-float build; all used IRQ vectors are present; neither firmware programs BOR option bytes; both join Wi-Fi with `AT+CWJAP=` (the port only re-joins more often, see F-14) |

### T7 – LoRa co-simulation detail

| Direction | Logical payload sizes | Result |
|---|---|---|
| CubeIDE node → Arduino gateway (ACKs from the Arduino) | 65, 129, 225, 256 B | all delivered intact |
| Arduino gateway → CubeIDE node (Command, BroadcastCommand) | 33, 36, 49, 81 B | all delivered intact |
| Arduino WOR gateway WakeProbe (type 6) → CubeIDE node | 0 B | dropped – the port has no type 6 |
| Arduino node → CubeIDE gateway | 129, 225, 256 B | delivered |
| Arduino node → CubeIDE gateway | 257, 353, 433, 577, 640 B | **rejected, no ACK; the Arduino node blocks about 38 s, then fails** |
| CubeIDE gateway → Arduino node (Command) | 33, 49 B | delivered |

Realistic Arduino frames (server schema): TUF-only Status 129 B, four-sensor Status 193–225 B, ACK Telemetry 193–209 B – these fit. FLASH_STATUS/FLASH_LAST/history replies on multi-sensor nodes (257–353 B) do not.

## 4. Findings

Severity follows the field-impact verifier where it ran. IDs in brackets are the review IDs (several reviewers found the same issue independently). Paths are relative to the repository root; `B/` = `WIOT_STM32CubeIDE/`, `A/` = `Node/IoT_Node_Encrypted/`.

### 4.1 Must fix before the port can replace the Arduino anywhere

**F-01 Gateway uses the retired MQTT topic layout – critical** [GW-01, LORA-01, SRV-01, GW-02, SRV-02, CODEC-08, SRV-03]
- `B/Core/Src/app/GatewayApp.cpp:16-22, 94-96` publishes to `<prefix>/<node>/Status` and `<prefix>/<node>/Telemetry`; `:24-35` forwards a direct command only if the topic ends in upper-case `/CMD`; `B/Core/Src/comm/EspAtMqttClient.cpp:292-312` subscribes to the example `EgSA/+/+/command`.
- Server: `region_topics.py:5-6` subscribes only to `wiot/+/+/+/data|status|cmd` and `wiot/+/+/broadcast`; `input_validation.py:30-47` rejects every other shape. Arduino: `A/src/app/GatewayApp.cpp:89-97` uses `status`/`data` under `wiot/{company}/{region}`.
- Proven by T6 and T8: nothing the port's gateway publishes is received; commands on the server's `…/3/cmd`, and even on the port's own example `…/3/command`, are dropped. The suffixes are string literals in code, so no `AppConfig.cpp` value can fix it; three topic constants in the example config are never used.
- Fix: port `A/src/comm/MqttTopicRouting.h` and the Arduino topic construction (prefix `wiot/{company}/{region}`, suffixes `status`/`data`/`cmd`, subscriptions `…/+/cmd` and `…/broadcast`).

**F-02 No watchdog; every fault is a permanent hang – high** [PLAT-01, PLAT-02]
- No IWDG module, HAL file or refresh anywhere (`B/Core/Inc/stm32f4xx_hal_conf.h:8-18`). `HardFault_Handler`, `Error_Handler` and the startup `Default_Handler` spin forever (`B/Core/Src/stm32f4xx_it.c:5-8`, `B/Core/Src/main.cpp:168-174`). The Arduino's handlers spin too, but its IWDG ends the spin within ~30 s; in the port nothing does.
- The Arduino arms a 30 s IWDG before radio/modem init and reloads it only at progress checkpoints (`A/src/platform/Watchdog.cpp`, `A/IoT_Node_Encrypted.ino:207`); it also uses it to escalate repeated network failures to a controller reset.
- Normal operation is unaffected; the cost is that any rare hang (peripheral lock-up, ESP stall, init failure) needs a site visit.
- Fix: add the IWDG (30 s), refresh at the same checkpoints, and make fault handlers record the cause and reset.

**F-03 PLL outside the F401's limits; crystal not used – high**  [PLAT-08, PLAT-09, SENS-08, LORA-07]
- `B/Core/Src/main.cpp:53-62`: HSI 16 MHz / PLLM 8 × PLLN 84 = 168 MHz VCO, / 2 = 84 MHz. The F401 device header `B/Drivers/CMSIS/Device/ST/STM32F4xx/Include/stm32f401xc.h:8614-8620` defines `RCC_PLLVCO_OUTPUT_MIN 192000000U` and `RCC_PLLN_MIN_VALUE 192U` (the F411/F407 headers allow 100 MHz / 50). ST's own LL clock utilities assert against exactly these device limits (`stm32f4xx_ll_utils.c:196, 205, 625-627` in STM32Cube_FW_F4 V1.28.3). The family-wide HAL check `IS_RCC_PLLN_VALUE` (50–432) and the generic HAL comment do not reflect the F401 limit, which is why the HAL accepts the setting. One review verifier disputed this finding on the basis of that generic range; the device header and the LL utilities settle it. A PLL that fails to lock sends the board into `Error_Handler` – a permanent hang (F-02).
- The tested Arduino build (flashing manual §09: "BlackPill F401CC") runs from the 25 MHz HSE crystal with PLLM 25, PLLN 336, PLLP /4 and no fallback (`variant_BLACKPILL_F401Cx.cpp:92-102`), so the boards have a working 25 MHz crystal. The port's HSI-derived baud rates drift with temperature.
- Fix: use the Arduino's exact clock tree (HSE 25 MHz, PLLM 25, PLLN 336, PLLP /4, PLLQ 7). Confirm the crystal marking on the PCB first; `POWER_DOWN_MODE_USER_GUIDE.md` §9 still mentions "Core board F401RCT6" (8 MHz), which contradicts the manual.

**F-04 Fabricated flow values in every message – medium (data integrity)** [CODEC-01, SENS-01, SRV-04, PLAT-07]
- `B/Core/Src/app/AppState.cpp:17-23` initialises the flow metrics to `{1.2, 0.8, 10, 200, 1500}`; they are replaced only when the flow meter is enabled (`B/Core/Src/app/Application.cpp:109-114`), which is off by default (`B/Core/Inc/config/AppConfig.hpp:39`); `TelemetryPayload.cpp:21-25` and `CommandHandler.cpp:154-158` copy them unconditionally.
- Proven by T6: the server accepts and stores them. For the default soil-only mask the server keeps them out of live cards, charts and consumption, but they appear in the message history, GOSTM table and CSV export. With TUF enabled, a GOSTM answered in the first 10 s after boot writes them as real samples.
- Fix: zero-initialise, and populate flow fields only for enabled meters (`A/src/comm/SensorPayloadMapper.h:49-91`).

**F-05 Failed or non-finite TUF reads corrupt server data – high** [SRV-05, CODEC-04, SENS-03, SRV-07, SENS-05]
- On a failed read the port zeroes all flow fields (`B/Core/Src/app/AppState.cpp:47-55`); on a partial failure it keeps `isValid=true` with zero period totals (`B/Core/Src/devices/FlowMeter.cpp:40-62`). Its v1 message has no validity fields, so the server's legacy rule (`flow_schema.py:74-80`) marks the zeros live-valid and period-valid. Demonstrated with the server's own `extract_flow_metadata`: port message → `live_valid=1, period_valid=1`; Arduino message for the same failure → both 0.
- Result: one failed TUF poll overwrites today's, this month's and this year's consumption with 0 until the next good poll (permanently if it is the last sample before a rollover).
- No `isfinite` check: a NaN register (e.g. `0xFFFF,0xFFFF`) passes as valid, and the server's `validate_message` then drops the entire Status, battery and soil included.
- Fix: per-group validity and `isfinite` checks as in `A/src/devices/TufSensor.cpp:128-200`, and the v2 flow fields (F-09).

**F-06 Debug console prints no numbers – medium (blocks bench testing)** [T5, LORA-09, PLAT-14]
- `B/Core/Src/platform/Stm32Platform.cpp:100-124` formats every integer with `%lld/%llu/%llX`. The build links newlib-nano (`--specs=nano.specs`), whose `_svfprintf_r` parses a single length qualifier (`memchr("hlL",…,3)` at `0x08007cd0` in the linked ELF) and whose `_printf_i` prints an unknown conversion character literally. Every integer and float prints as `ld`, `lu` or `lX`.
- Raw frame hex dumps are hard-wired on (`B/Core/Inc/config/AppConfig.hpp:86-87`); there are no log levels or timestamps.
- Fix: format with 32-bit types (`%lu` and casts) or a custom integer formatter; add a debug switch modelled on `A/src/platform/DebugLog.h`.

**F-07 ESP8266 enable/reset pins never driven – medium, critical if the PCB has no EN pull-up** [GW-05, SRV-11, PLAT-12]
- Per the Arduino's schematic note, PB7 = ESP_EN and PB8 = ESP_RST; the Arduino enables and hardware-resets the module on every boot and in recovery (`A/src/comm/MQTT.cpp:170-183`). The port never configures PB7/PB8 (not in `B/Core/Src/main.cpp:78-101` or the `.ioc`) and has no `AT+RST`.
- Fix: replicate `resetAndWakeEsp8266()`. Measure whether ESP_EN has a pull-up before the first gateway test.

**F-08 Default sensor configuration differs from the Arduino – medium** [SENS-02, CODEC-11]
- `B/Core/Inc/config/AppConfig.hpp:29-54`: node 3, HNDA only, addresses TUF 2 / HNDA 1 / Sondas 3, no range or uniqueness checks. Arduino `A/src/config/AppConfig.h:471-562`: TUF only, addresses TUF 1 / Supmea 2 / HNDA 3 / Sondas 4, compile-time checks.
- On the Arduino's bus the port's HNDA driver reads the TUF meter's flow registers and reports impossible soil values marked valid (reproduced by the sensors reviewer with the port's unmodified driver).
- Fix: align defaults, add the Arduino's `static_assert`s, make the node ID a build option.

### 4.2 Interoperability and protocol gaps

**F-09 Old v1 schema – medium** [SRV-08, CODEC-09]. Status fields 20–40 and Telemetry fields 24–51 are missing (power mode/state, reset counters, sample sequence and provenance, flow v2 metadata, secondary meter, flash/history). The server shows "Unknown / legacy", 0/0 reset counters, untrusted RTC, and always uses its own arrival time. Fix: regenerate from `A/src/generated/sensor.proto`; raise the codec buffer to 640 (F-11) at the same time.

**F-10 No command acknowledgements; commands 5–14 do nothing – medium** [SRV-06, CODEC-02, LORA-03, CODEC-05, CODEC-03, SRV-09, PLAT-06]
- The port drops `request_id`, replies only to GOSTM and without correlation (`B/Core/Src/app/Application.cpp:41-65`; `handleCommand` returns `void`). The server marks every command `outcome_unknown` after 30 s (`command_queue.py:160-178, 305-310`); queued (next-Status) SRATE/STRAN are re-sent up to 3 times.
- VALVE is always rejected with no reply, and `node_status=0` ("commanded closed") is reported from boot where the Arduino reports 2 ("unknown") until a command or restored state. The port's "conflicts with AS32 AUX" reason matches the Arduino's LoRa behaviour up to early November; the current Arduino moved the valve STBY line to PB12 (no conflict with AUX on PC13) and drives the TB6612 valve on LoRa nodes. The port has no valve driver at all.
- WAKE, CLEAR_POWER_RESETS, CLEAR_WDT_RESETS and the five flash commands fall into "Unknown CMD ID" silently.
- Fix: port `A/src/comm/CommandHandler.*`, `CommandReplayCache.h` and the reply logic in `A/IoT_Node_Encrypted.ino:86-178`.

**F-11 LoRa logical capacity 256 B instead of 640 B – medium** [LORA-02, GW-04, SRV-10, CODEC-09]. `B/Core/Inc/radio/LoraLink.hpp:22` (`payload[256]`), `B/Core/Src/radio/LoraLink.cpp:29, 49` (16-bit mask). Fragments of a larger message are rejected before the ACK is sent (`:846-865`), so an Arduino node retries 3 × 12 s and fails (T7). The effective protobuf limit for the port's own encoder is 223 B. Fix: port the Arduino's 640-byte/32-bit version (`A/src/radio/LoraLink.*` – otherwise nearly identical).

**F-12 LoRa receive assembly buffer smaller than the UART ring – medium** [LORA-04]. `drainLoraUart()` copies the whole 1023-byte ring into a 268-byte buffer and resets it on overflow, discarding complete valid frames after a gateway stall (`B/Core/Src/radio/LoraLink.cpp:303-337`). The Arduino's 652-byte buffer always holds its 511-byte ring.

**F-13 No wake-on-radio – medium** [LORA-05, GW-03]. No WakeProbe type 6, no Mode 1/2/3 handling. A CubeIDE gateway cannot reach Arduino nodes in LORA_WOR except during their 5 s Mode-0 windows; a CubeIDE node drops the Arduino WOR gateway's probe (harmless, counted as `frag_drop`).

**F-14 MQTT client robustness – medium** [GW-09, SRV-12, GW-08, GW-07, GW-14, GW-15]
- Keepalive: `lastActivityMs_` is refreshed by inbound traffic too (`B/Core/Src/comm/EspAtMqttClient.cpp:374, 430-440`). Proven by T8: 80 s of inbound-only traffic produced zero client packets; a broker disconnects at 67.5 s. No PINGRESP tracking, so a half-open link is not detected.
- After a send error the socket is never closed (`AT+CIPCLOSE`), and `ALREADY CONNECTED` is treated as a new link, so a second MQTT CONNECT goes out on a live session.
- No staged recovery: every failed TCP/MQTT open re-runs `AT+CWJAP` (up to 25 s, LoRa not serviced). An `+IPD` segment over 640 bytes drops the connection; AT replies are matched by substring.

**F-15 Gateway forwards commands unvalidated – low** [LORA-06, GW-10]. The Arduino gateway decrypts each command and rejects garbage or a payload whose node differs from the topic node (`A/src/comm/MQTT.cpp:347-364`); the port relays any 1–256-byte payload.

### 4.3 Behaviour differences

| ID | Difference | Severity |
|---|---|---|
| F-16 [CODEC-06, SENS-06] | STIME has no range check, ignores HAL errors and sets no trust flag; T9: STIME 0 → RTC 2066-01-01, 1999 → 2095, a millisecond epoch → 2051. The Arduino accepts only 2024-01-01 ≤ t < 2100-01-01 and verifies the read-back. | low (the server always sends valid time) |
| F-17 [CODEC-07, SRV-13] | SRATE/STRAN accepted up to 4,294,967 s (Arduino ≤ 86,400 s); larger values make the server reject every GOSTM reply. | low |
| F-18 [SENS-11, PLAT-11] | "RTC set" detection uses a magic in backup register DR0, which the Arduino uses for Supmea state; flashing the port over an Arduino board resets the clock to 2024-01-01. | low |
| F-19 [SENS-07, SENS-09] | Modbus response timeout 350 ms (Arduino 2,000 ms); no 100 ms gap between TUF requests; exception replies are retried. Effect unproven without the real meters. | low |
| F-20 [PLAT-10, SENS-10, LORA-10] | All sensors are read in one blocking pass with no command servicing; the Arduino polls one sensor per pass and services LoRa during Modbus waits. Command/ACK latency grows by up to ~1.7 s when sensors are absent. | low |
| F-21 [LORA-08] | The node's fragment-ACK policy is correct only because `APP_UPLINK` and `APP_UPLINK_LORA_TO_GATEWAY` are both undefined (0 == 0) in `LoraLink.cpp:1065`. | low |

### 4.4 Build and documentation

| ID | Issue | Severity |
|---|---|---|
| F-22 [T1] | Does not build as shipped: `AppSecrets.hpp` and `AppConfig.cpp` must be created from the `*.example` files (documented only in the root README). | low |
| F-23 [PLAT-17] | CMake builds at -O0 when no build type is given (65.6 KB vs 38.9 KB), and the toolchain file hard-codes one PC's CubeIDE path. | low |
| F-24 [PLAT-18] | An unreferenced CMSIS 5.9.0 pack (~49 MB, 917 sources) sits in `Drivers/{Core,Core_A,DAP,DSP,NN,RTOS,RTOS2,Device,Include}`. | low |
| F-26 [PLAT-20] | The `.ioc` lacks HSE, IWDG, SPI1, TIM10 and the valve/ESP pins; regenerated files have no USER CODE sections. | low |
| F-27 [GW-16] | MQTT client ID is a fixed literal; two gateways built from the example take over each other's session. | low |
| F-28 [SRV-14, CODEC-10, LORA-11, GW-13, PLAT-19, SENS-12] | `README.md:3, 45` and `VALIDATION.md:10, 18` claim the schema, topics, command handling and timings are preserved and that the server needs no migration. The quoted "identical" hash is the port's own v1 schema. Only the envelope claim holds. | medium (misleading) |

### 4.5 Missing features (present in the Arduino, absent in the port)

Watchdog with reset-cause capture and persistent WDT/power-reset counters; RTC_PERIODIC, REMOTE_WAKE, RTC_QUEUED and LORA_WOR power modes and the WAKE command; E32 Mode 1/2/3 handling; SPI-flash journal and history download (commands 9–14); latching valve; Supmea SUP-FMC240 driver with period accumulator and Cairo calendar; protobuf v2 fields; command ACKs and replay cache; direct-MQTT sensor-node role; SIM800 transport; Wi-Fi credential fallback and serial provisioning; staged network recovery; RTC trust (`sample_time_valid`); gateway command validation; LITE/FULL debug levels.

## 5. Interoperability with the current server

| Deployment | Result |
|---|---|
| CubeIDE node + Arduino gateway | Works partially: data and commands flow (T7). Fabricated flow values (F-04), failed-read zeros stored as valid (F-05), no command confirmation (F-10), v2 fields missing (F-09). |
| Arduino node + CubeIDE gateway | Not functional: nothing reaches the server and no per-node command reaches a node (F-01). With topics fixed: replies over 256 B lost (F-11), no wake probe for WOR nodes (F-13). |
| CubeIDE node + CubeIDE gateway | Not functional (F-01). |

## 6. Recommended path

**Step 0 – before flashing any board:** F-03 (clock), F-02 (watchdog and fault reset), F-06 (printing), F-04 and F-05 (data integrity), F-08 (defaults), F-07 (ESP pins).

**Step 1 – interoperate with the current server and Arduino devices:** F-01 (topics), F-09 (schema), F-10 (ACKs and commands), F-11 and F-12 (LoRa buffers), F-14 (MQTT robustness), F-16 and F-17 (validation).

**Step 2 – feature parity:** reset counters → Supmea → SPI-flash journal → power modes (WOR first, as deployed) → valve → direct-MQTT/SIM800 → debug levels.

**Recommended approach:** do not re-implement these features by hand. Most of the Arduino firmware is hardware-independent C++ – the LoRa co-simulation compiled the Arduino's `LoraLink.cpp` unchanged against a small shim, and the Arduino's own host suites already compile its storage, MQTT, RTC/Supmea, WOR and watchdog-counter modules on the PC. The port already has a clean `Platform` layer. A thin Arduino-compatibility layer on top of it (`HardwareSerial` → `UartPort`, `millis/delay/digitalWrite/pinMode`, and HAL-backed replacements for `IWatchdog`, `STM32RTC`, `SPI` and EEPROM emulation) would let the CubeIDE project compile the Arduino `src/` modules directly. That keeps one source of truth for the protocol and lets the existing Arduino host tests run against the CubeIDE build.

## 7. Reproducing the tests

The harness used for T6–T9 is in `WIOT_STM32CubeIDE/Tests/host_parity/` (see its README). Run it with:

```powershell
powershell -ExecutionPolicy Bypass -File WIOT_STM32CubeIDE\Tests\host_parity\run_all.ps1
```

It needs a host `g++` and Python 3 with the server's packages, uses only the `*.example` config files (copied to a temp folder), and writes nothing into the repository. Every check encodes the Arduino behaviour or the server contract, so open findings show as `FAIL`; on 20 November 2026 it reported 4 of 5 suites failing (end-to-end 17/28, gateway 6/13, co-simulations 9/10 and 5/10, RTC passing). It exits 0 only when the port reaches parity on everything it covers. The host files under `Tests/` are not part of the CubeIDE or CMake firmware builds.

## 8. Fix status (20 November 2026)

Sources before the fixes: `backups/before_cubeide_parity_fixes_20261120/`. After the fixes both CubeIDE configurations build with 0 errors and 0 warnings, and the parity suite `WIOT_STM32CubeIDE/Tests/host_parity/run_all.ps1` passes every check (end-to-end 32/32, RTC, gateway 16/16, both LoRa co-simulations 10/10). See `WIOT_STM32CubeIDE/VALIDATION.md`.

| Finding | Status | Change |
|---|---|---|
| F-01 topics | Fixed | `wiot/<company>/<region>/<node>/status\|data`, subscriptions `/+/cmd` and `/broadcast`, Arduino `MqttTopicRouting` parser; identity from `APP_MQTT_COMPANY/REGION/NODE_ID` |
| F-02 watchdog | Fixed | IWDG ~30 s from boot, refreshed at loop and bounded-wait checkpoints; fault handlers and `Error_Handler` reset; reset cause printed at boot |
| F-03 clock | Fixed | 25 MHz HSE, PLL 25/336/4 (VCO 336 MHz) as the tested Arduino build; in-spec HSI fallback 16/336/4 |
| F-04 fabricated flow | Fixed | metrics zero-initialised; flow fields only for an enabled meter |
| F-05 failed/NaN TUF reads | Fixed | per-group validity, `isfinite`, flow v2 validity fields (server no longer infers "valid") |
| F-06 debug numbers | Fixed | integer printing without `%ll`; raw hex dumps behind `APP_DEBUG_RAW_FRAMES` (off) |
| F-07 ESP8266 pins | Fixed | PB7 enable / PB8 reset sequence at boot and in staged recovery |
| F-08 defaults | Fixed | Arduino defaults (node 1, TUF only, addresses 1/3/4) with range/uniqueness checks |
| F-09 schema | Fixed | Arduino/server `sensor.proto` (SHA-256 `5d79…a728`); v2 fields populated as on the Arduino with flash disabled |
| F-10 ACKs/commands | Fixed | correlated ACK replies and replay cache; VALVE, WAKE, the counter clears and the flash commands 9-14 were ported on 20 November 2026 (row 4.5) |
| F-11 LoRa 256 B | Fixed | 640-byte logical messages, 32-bit fragment mask |
| F-12 RX buffer | Fixed | drain bounded by buffer space, parse, drain again |
| F-13 WOR | Fixed | WakeProbe type 6 recognised; LORA_WOR and the other power profiles ported on 20 November 2026 (row 4.5) |
| F-14 MQTT robustness | Fixed | outbound-based keepalive, PINGRESP timeout, CIPCLOSE before reconnect, line-matched `CONNECT`, parser reset, staged recovery, 640-byte publish/1 KB receive buffers |
| F-15 gateway validation | Fixed | decrypt + topic/payload node check before forwarding |
| F-16 / F-17 validation | Fixed | STIME range + read-back + DR14 trust marker; SRATE/STRAN ≤ 86,400 s |
| F-18 RTC DR0 | Fixed | "time set" from the hardware INITS flag; DR0–DR13 left free for the Arduino map |
| F-19 Modbus timing | Fixed | 2,000 ms response timeout, 100 ms between TUF requests, no retry of exception replies |
| F-20 sensor polling | Fixed | one sensor per pass (Arduino `SensorPollCycle`) and LoRa/MQTT commands serviced every 100 ms during Modbus waits |
| F-21 ACK macros | Fixed | `APP_UPLINK` defined per role |
| F-22 private files | Documented | README step 1 |
| F-23 CMake | Fixed | default Release (-Os); toolchain path overridable |
| F-24 CMSIS pack | Fixed | 22 Nov 2026: confirmed unreferenced by `.cproject`, `CMakeLists.txt` and the repository scripts, then moved (not deleted) to `backups/cmsis_5.9.0_pack_from_WIOT_STM32CubeIDE_Drivers_20261122/` with a restore note |
| F-26 .ioc | Fixed (open once in CubeMX) | 22 Nov 2026: `.ioc` updated by hand to the real hardware (HSE 25 MHz with PLL 25/336/4/7, IWDG, SPI1 + PA4 CS#, TIM10, every GPIO the code uses with the code's names, UART pull-ups, `BackupPrevious`); `main.h`, `stm32f4xx_it.c/.h` and `stm32f4xx_hal_msp.c` rewritten in the CubeMX template with the port's code in USER CODE blocks. No CubeMX is installed on the build PC, so the file has not been opened in CubeMX 6.16.1 yet |
| F-27 client ID | Fixed | derived from company/region/node |
| F-28 docs | Fixed | README and VALIDATION rewritten |
| 4.5 missing features | Ported | **Ported 20 Nov 2026:** STM32duino-compatible flash EEPROM and persistent IWDG/power-reset counters with commands 7/8 (differential test against the unmodified Arduino counter sources on one shared EEPROM image: identical counts and byte-identical images in 9 scenarios, including alternating firmwares). **Ported 20 Nov 2026:** Supmea SUP-FMC240 driver, flow manager, RTC calendar accumulator and Cairo/UTC/fixed calendar (differential test running the unmodified Arduino `SupmeaSensor.cpp`, `FlowMeterManager.cpp`, `SupmeaPeriodAccumulator.cpp` and `RTC.cpp` against the port: 4 build variants x 5 multi-boot scenarios x 4 firmware orders, bit-identical metrics and persisted state; calendar keys identical over 1.37 M epochs per variant). **Ported 20 Nov 2026:** S25FL064L SPI-flash journal, stored Status and LAST/TODAY history download with commands 9-14, plus the Arduino one-sensor-per-pass loop (the Arduino's own `archive_test.cpp` scenarios and `journal_test.cpp` run against the port: all pass, and the 8 MB flash model is byte-identical to the Arduino run in all 10 scenarios). **Ported 20 Nov 2026:** all power profiles (LORA_WOR Stop, REMOTE_WAKE, RTC_PERIODIC and RTC_QUEUED Standby), the WAKE command and the gateway WOR transmit path (the Arduino's own `wor_stop` and `remote_wake` host tests run against the port's generated `PowerManager.cpp`: 99 WOR scenarios and both remote-wake suites pass, identical to the Arduino source; every profile builds with 0 warnings; HAL Stop/Standby/EXTI/RTC-alarm behaviour still needs on-board verification). **Ported 20 Nov 2026:** TB6612FNG latching valve with command 5 (the Arduino's own `valve_test.cpp`: 14/14 scenarios on both drivers). **Ported 20 Nov 2026:** direct-MQTT sensor node, SIM800 (node and gateway), Arduino network retry policy, Wi-Fi fallback store and console provisioning (ESP8266 and SIM800 emulators, frames accepted by the server's own decoding). **Ported 20 Nov 2026:** FULL/LITE/off debug levels with the Arduino structured events, the Arduino watchdog (generated `Watchdog.cpp`: configurable timeout, crash-stage record, self-test, deliberate fast reset), command servicing during Modbus waits, and the battery/SPI/LoRa-network-ID/AS32-RSSI settings (reset-counter test now boots the port through its generated watchdog code; 256 reset-flag combinations classified identically). Nothing remains Arduino-only |
