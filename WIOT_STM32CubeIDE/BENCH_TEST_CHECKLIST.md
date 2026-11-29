# Bench-test checklist for the CubeIDE port

The host parity suite (`Tests/host_parity/run_all.ps1`) shows that the port's logic
behaves like the Arduino firmware. It cannot show that the HAL code drives the real
board correctly. This checklist covers what only the board can prove: clocks, UARTs,
IWDG and reset flags, Stop/Standby and wake-up, SPI flash, the valve pulse, flash
sector-5 commits, the modems and current draw.

Work through the sections in order. Section 1 must pass before anything else is
worth testing. Each section names the Arduino guide that explains the background.
The port prints the Arduino's console messages, so the expected lines in those
guides apply; section 11 lists the few exceptions.

## 0. Before you start

- [ ] Build with your own `AppConfig.cpp`/`AppSecrets.hpp`, not the `*.example`
      files. Never flash the example AES key to a node that talks to the real server.
- [ ] Flash with sector erase, not full-chip erase. The program uses sectors 0-4
      only, so sector 5 (the EEPROM image: reset counters, Supmea checkpoint, Wi-Fi
      fallback, valve state) survives a normal download. Several tests depend on that.
- [ ] Debug console: USART2, PA2 TX / PA3 RX, 115200 8N1. Open it before reset and
      save every log to a file.
- [ ] The IWDG is frozen only while the debugger halts the core. Run the watchdog
      timing tests without breakpoints, ideally with the ST-LINK unplugged.
- [ ] Valve coil disconnected until section 8. Use a current-limited supply.
- [ ] If you will use CubeMX: open `WIOT_STM32F401RC.ioc` once in STM32CubeMX 6.16.1
      and check the pinout and clock tree against this list before regenerating
      (README, section "CubeMX"). The file was updated by hand.
- [ ] Note in the results table (section 12): date, board, build configuration,
      settings changed from the defaults, firmware size, log file name.

Console lines look like `[tick_ms=1234][INFO][CMD] received request=42 ...`.
`tick_ms` stops during STM32 Stop, so use RTC epochs for wall time.

## 1. Boot and normal operation (NORMAL profile, LoRa uplink, FULL debug)

| # | Step | Pass when |
|---|---|---|
| N1 | Power up and read the boot log. | `boot role=SENSOR node=<your node> topics=wiot/<company>/<region> ...`, `boot_reset cause=... wdt_resets=... power_resets=... watchdog_ms=30000`, `Hardware watchdog: armed, timeout=30000 ms`, the Arduino banner (`EgSA IOT Water Monitoring project`), `Clock: 25 MHz HSE, 84 MHz SYSCLK` (not `HSI fallback`; this line is the port's own), `Battery voltage: x.xx V`, the `RS485 sensors` block with each sensor `ENABLED`/`DISABLED` and its address, `RS485 bus ready: 9600 baud, 8N1`, and `Power mode: NORMAL (continuous operation; Standby disabled)`. |
| N2 | Check every UART. | Console readable; RS485 sensors answer at 9600; E32 frames decode at the gateway. Garbage on all of them points at the clock (HSE crystal). |
| N3 | Let each enabled sensor (TUF, Supmea, HNDA, Sondas) complete a few cycles. | Values match the meter displays; validity flags true. |
| N4 | Measure the battery input with a multimeter. | Reported voltage within your tolerance. If not, set `APP_BATTERY_CALIBRATION_FACTOR` (and check the divider settings) and rebuild. |
| N5 | Watch Status reach the server through the gateway. | `status_ready node=... sequence=... source=...` on the node; the server shows the same values and sequence. |
| N6 | From the server send GOSTM, SRATE, STRAN and STIME, one at a time, each with a new request ID. | For each: `received request=<id> command=<name>(<n>)`, `result request=<id> ... outcome=applied` (or `accepted`), `reply_ready request=<id> ...`, and a matching ACK on the server. SRATE/STRAN also print `New Sampling Period: <n> sec` / `New Transmission Period: <n> sec`; STIME prints `CMD: SYNC_RTC`, `RTC synced from epoch (verified)`, `Current RTC time is : <UTC time>` and `RTC synced to epoch: <epoch>`. |
| N7 | Leave it running for 1 hour. | No reset; the boot banner does not appear again. |
| N8 | Send STIME, wait 24 h, compare the node's Status epoch with the server's clock. | Drift recorded. The RTC runs from the internal LSI oscillator, as on the Arduino, so expect drift; it shifts calendar boundaries and sleep alarms. Compare with the Arduino on the same board if you have the numbers. |

## 2. Debug levels

Background: Arduino `DEBUG_LOGGING_GUIDE.md`, "Step-by-step bench check".

| # | Step | Pass when |
|---|---|---|
| D1 | FULL (default): repeat N1 and send one GOSTM. | Detailed sensor, power and LoRa prints plus the one-line events, including `sample_begin`/`sample_complete` and the LoRa `tx_begin`, `tx_fragment`, `tx_complete` and `rx_complete` lines. |
| D2 | Rebuild with `APP_DEBUG_LITE true`, send GOSTM and FLASH_STATUS. | Only one-line `[tick_ms=...][LEVEL][MODULE] event key=value` lines: `boot_reset`, `received`, `result`, `reply_ready`, `status_ready`, warnings and errors. No sensor readings, heartbeats, power snapshots or LoRa fragment lines (those are FULL-only, as on the Arduino). `APP_DEBUG_RAW_FRAMES true` still prints no hex dumps in LITE. |
| D3 | Rebuild with `APP_ENABLE_DEBUG false`. | Console stays blank through reset, sampling, commands and wake; the server still receives Status and command replies. |
| D4 | Rebuild with FULL again for the rest of the tests. | |

## 3. Watchdog and reset counters

Background: Arduino `WATCHDOG_RECOVERY_AND_TEST_GUIDE.md` §7 and `WDT_RESET_COUNTER_GUIDE.md`.

| # | Step | Pass when |
|---|---|---|
| W1 | Note the WDT count N and power count P from `boot_reset` and from the server's Status. | Both agree. |
| W2 | Press NRST. | `Reset cause: software/pin/other reset (not counted)`; N and P unchanged. |
| W3 | Remove and restore power. | `RESET CAUSE: power-on/brownout`; P+1, N unchanged. |
| W4 | Build with `APP_WATCHDOG_SELF_TEST_MODE APP_WATCHDOG_SELF_TEST_AFTER_SETUP`, flash, start a stopwatch at `WATCHDOG SELF-TEST: deliberately blocking at watchdog self-test after setup`. | Reset after about 30 s (LSI tolerance; record the time). Next boot: `RESET CAUSE: independent hardware watchdog timeout`, `Last watchdog stage: watchdog self-test after setup`, `WATCHDOG SELF-TEST PASS: reset recovered from watchdog self-test after setup`; N+1, P unchanged; Status reports N+1. |
| W5 | Repeat W4 with `APP_WATCHDOG_SELF_TEST_MAIN_LOOP`. | Same, with `watchdog self-test in main loop`; N+2. |
| W6 | Rebuild with `APP_WATCHDOG_SELF_TEST_DISABLED`, flash (sector erase), restart. | Counts unchanged by the reflash. |
| W7 | Send CLEAR_POWER_RESETS (7), then CLEAR_WDT_RESETS (8), each with data 0 and a new request ID, addressed to this node. | Only the selected count goes to 0; ACK success. With data ≠ 0, broadcast, request ID 0 or the wrong node: rejected, nothing cleared. Repeating the same request ID gives the original result without a second flash write. |
| W8 | Reboot after the clears. | Zeros kept. |
| W9 | Disconnect one RS485 sensor for 5 sample cycles. | Each request times out after about 2 s (code 226 = timeout, e.g. `HNDA sensor read failed, code=226`; the TUF retries once and then stops for that cycle with `TUF live-data read failed, code=226`), later cycles continue, no watchdog reset. |
| W10 | Time a flash-sector-5 commit: watch the gap in `tick_ms` around a counter clear or valve command. | Commit completes well inside 30 s (expect about 1-2 s). While sector 5 is erased the CPU stalls, so bytes arriving on a UART can be lost; the node must recover on the next frame, as on the Arduino. |

The 250 ms deliberate reset is tested in Q3 (network second stage).

## 4. Commands during Modbus waits

Background: Arduino `SIM_MQTT_COMMAND_PRIORITY_FIX_GUIDE.md`, steps 5-6.

| # | Step | Pass when |
|---|---|---|
| M1 | Unplug the TUF meter (keep it enabled). During its timeouts send GOSTM, then SRATE. | `received request=...` appears while the TUF read is still timing out (between the sensor's request and its timeout), and the reply reaches the server before the next routine Status. Record send-to-ACK latency. |
| M2 | Unplug all enabled sensors; send commands during the timeouts. | Commands still serviced; the following Status shows zero values with validity flags false. |
| M3 | Reconnect the sensors. | Valid readings return on the next cycle. |
| M4 | If you have a Modbus simulator, delay its reply to about 1.5 s. | The reading is still accepted (the interrupt-driven RS485 receiver and 4 ms frame gap work at 9600). |

## 5. Supmea and calendar consumption (only with `APP_ENABLE_SUPMEA_SENSOR true`)

Background: Arduino `SUPMEA_RTC_RESET_FIX_AND_TEST_GUIDE.md`, tests 1-4. Simulator: fixed unit code 3 (m3/h), fixed values.

| # | Step | Pass when |
|---|---|---|
| S1 | Boot without STIME on a board with no trusted clock. | Supmea live and total values update; `RTC trusted    : NO` and quality `TIME_UNCERTAIN`; no reset. |
| S2 | Send STIME once. | `CMD: SYNC_RTC`, `RTC synced from epoch (verified)`, `Current RTC time is : <UTC time>`, `RTC synced to epoch: <epoch>`. Next Supmea sample: `RTC trusted    : YES`. Without a saved baseline: `Supmea flash checkpoint starting: initial baseline` then `Supmea period state saved to EEPROM: initial baseline (<n> ms)`. Record `<n>`. |
| S3 | Raise the simulator forward total by exactly 1.000 m3. | Day, month and year consumption each rise by 1.000 m3. |
| S4 | Reset the MCU (keep backup power and simulator totals). | Consumption restored, not doubled or zeroed; clock still trusted. |
| S5 | Optional: move the board to the Arduino firmware and back. | Consumption carries over in both directions (same RTC backup and EEPROM layout). |

## 6. SPI flash journal (S25FL064L on SPI1)

Background: Arduino `SPI_FLASH_TEST_PLAN.md`, tests F01-F23 apply unchanged. Do at least these:

| # | Step | Pass when |
|---|---|---|
| F1 | Boot with the chip fitted; scope SCK once. | `probe jedec=0x016017 state=... capacity_bytes=8388608`; SCK about 2.6 MHz (`APP_FLASH_SPI_HZ` 4 MHz rounds down to 2.625 MHz). |
| F2 | Power off, remove the chip, boot. | `flash_log.state` 1 (Missing), probe retried every 5 s, Status still sent (`live_fallback`), no reset loop. |
| F3 | Send CLEAR_FLASH before STIME, then STIME, then CLEAR_FLASH. | First clear rejected (untrusted time), second accepted; FLASH_STATUS shows the new generation. |
| F4 | Let three full sensor cycles finish; send FLASH_LAST. | One record per completed cycle; FLASH_LAST holds all sensors, battery and original time. |
| F5 | Press reset, then power-cycle. | Same generation and records; nothing formatted automatically. |
| F6 | Pull power during writes and during CLEAR_FLASH, several times. | Previous or completed generation only; no garbage records; boot not blocked. |
| F7 | FLASH_TODAY, then FLASH_CANCEL during a second download. | All of today's rows reach the server with a successful end; cancel ends the transfer cleanly. |
| F8 | Send GOSTM during a history download. | Reply arrives before the next history packet. |

## 7. Power modes

Background: Arduino `POWER_DOWN_MODE_USER_GUIDE.md` §6 and §10, `REMOTE_WAKE_USER_GUIDE.md` §6, `NEW_POWER_MODES_USER_GUIDE.md`, `LORA_WOR_RX_WAKE_GUIDE.md`.

Hardware first: E32 M0/M1 external pull-ups, RS485 DE pull-down (needed for the Standby profiles).

| # | Step | Pass when |
|---|---|---|
| P1 | RTC_PERIODIC: controller and LoRa `APP_COMPONENT_MODE_POWER_DOWN`, `APP_POWER_SLEEP_SECONDS 30UL`. | Banner `Power configuration:` lists the policies. Sample, acknowledged Status, command window (a gateway command sent then runs), Standby, wake about 30 s later. Boot after wake: `Reset cause: Standby wake (not counted)`, counters unchanged. Remove the gateway ACK: node stays awake; restore it: it sleeps again. 20 cycles. |
| P2 | RTC_QUEUED: controller `APP_COMPONENT_MODE_QUEUED`, LoRa POWER_DOWN. Queue GOSTM or SRATE on the server while the node sleeps. | Not executed while asleep; executed once in the 20 s window after the next Status; one ACK; no repeat. |
| P3 | REMOTE_WAKE: controller `APP_COMPONENT_MODE_REMOTE_WAKE`, LoRa NORMAL. | `Power: REACHABLE_IDLE; sensor work paused, radio and watchdog remain active`. WAKE 15 and WAKE 60: matching ACK, fresh Status, idle again after the lease. A repeated request ID does not extend the lease. |
| P4 | LORA_WOR: controller `APP_COMPONENT_MODE_LORA_WOR`, LoRa `APP_COMPONENT_MODE_WAKE_ON_RADIO`; gateway built with `APP_LORA_GATEWAY_WOR_TX 1`. Send STIME while awake; set SRATE/STRAN ≥ 150 s. | `Power: WOR wake source=UART_RX ...`; `Power: WOR Stop requested; alarm_epoch=...`; heartbeats about every 15 s; no IWDG reset across several report intervals. |
| P5 | LORA_WOR: send GOSTM 20 times while the node is in Stop. | Each wakes the node on PA12, runs, replies and returns to Stop. Console text after each wake is readable (the clock was restored after Stop). |
| P6 | LORA_WOR with `APP_LORA_WOR_WAKE_SOURCE APP_LORA_WOR_WAKE_SOURCE_AUX`. | Same as P5 with the wake on PC13. |
| P7 | Current: measure the whole board in NORMAL idle, LORA_WOR Stop, REMOTE_WAKE idle and RTC_PERIODIC Standby, over at least 10 cycles, ST-LINK and USB disconnected. | Values recorded. Compare with the Arduino figure in `Documentation/Validation/LORA_WOR_9MA_BENCH_RESULT_20261029.md`. |
| P8 | Direct-MQTT ESP8266 build with controller POWER_DOWN and `APP_WIFI_POWER_MODE APP_COMPONENT_MODE_POWER_DOWN`. | `Power: closing MQTT/TCP before ESP8266 deep sleep`, `Power: ESP8266 entered deep sleep`, Standby; on wake PB8 resets the ESP and MQTT reconnects. With the access point off the node retries instead of sleeping blindly. |

## 8. Latching valve (TB6612FNG)

Background: Arduino `LATCHING_VALVE_USER_GUIDE.md` §2 and §5. That guide still says STBY is on PC13 and that LoRa builds inhibit the valve; both the current Arduino source and the port use **PB12 for STBY** (AIN1 PB9, AIN2 PB15, cutoff TIM10), so the valve works in LoRa builds.

**The defaults allow actuation:** 50 ms pulses with polarity confirmed, as in the current Arduino source. Check both pulse lengths and `APP_VALVE_OPEN_AIN1_HIGH` against the valve datasheet before step V4.

| # | Step | Pass when |
|---|---|---|
| V1 | Fit the 10 kΩ STBY pull-down. Scope STBY through power-on, NRST, boot and Standby. | STBY low throughout. |
| V2 | Coil disconnected. Send VALVE 1, wait 2 s, VALVE 0. Scope STBY, AIN1, AIN2 and the outputs. | One pulse each, the configured length, opposite polarity; STBY low between pulses; ACKs match the request IDs; Status `node_status` 1 then 0. |
| V3 | Repeat the same state; send data 2; send the opposite command within 1 s. | No pulse for the repeat; data 2 and the too-fast command rejected without changing the state. |
| V4 | Connect the coil on a safe rig at the approved voltage. Measure current, VM overshoot and driver temperature. | Valve moves; no current between pulses. |
| V5 | Reset after a completed open, then after a close. | No pulse at boot; last state restored. |
| V6 | Reset during a pulse (controlled rig). | Bridge off; boot reports `node_status` 2 (Unknown); no automatic recovery pulse. |

## 9. Direct MQTT, SIM800 and the gateway (only for the builds you will use)

Background: Arduino `NETWORK_RECOVERY_USER_GUIDE.md` and `SIM_MQTT_COMMAND_PRIORITY_FIX_GUIDE.md`.

| # | Step | Pass when |
|---|---|---|
| Q1 | ESP8266 node (`APP_UPLINK APP_UPLINK_MQTT_DIRECT`): join, subscribe, publish for 5 min (more than two 45 s keepalive windows). | Status on `wiot/<company>/<region>/<node>/status`; commands from `/cmd` and `/broadcast` answered with matching ACKs. |
| Q2 | Configured Wi-Fi unavailable, no saved fallback. | `Enter new fallback WiFi credentials in the serial monitor.`; after a successful join with typed credentials, `WiFi credentials saved and verified in flash.`; next boot uses them. |
| Q3 | Keep the network unavailable and scope the modem RST pin (ESP8266 PB8, 100 ms low; SIM800 PB0, 250 ms open drain). | `[NETWORK] Failed attempt, stage 1: 1/10` … `10/10`, `[NETWORK] First retry budget exhausted: resetting active modem RST`, modem pulse, STM32 keeps running. Stage 2 counts again to 10, then `[NETWORK] Second retry budget exhausted: resetting modem RST + STM32`, `******** SYSTEM RESET REQUESTED ********`, reset within about 0.25 s. Next boot: IWDG cause, `Last watchdog stage: deliberate recovery reset`, WDT count +1. |
| Q4 | Restore the network partway through stage 1. | `[NETWORK] Connected; retry recovery cleared (stage 1, 0 failures)`; a fresh outage needs another 10 failures before a modem reset. After a stage-1 modem reset the log also shows `[NETWORK] Modem reset finished; starting second retry budget`. |
| Q5 | Network up, broker blocked. | No network-stage failures counted from MQTT errors alone; the link is refreshed after three broker failures. |
| Q6 | SIM800 (`USE_SIM800`): set `kApn`/`kNetworkUser`/`kNetworkPassword` in your `AppConfig.cpp`. | Registration and GPRS attach succeed; record how long each takes. The whole GPRS attach must finish well inside 30 s: as on the Arduino, a longer attach resets the board (next boot: `Last watchdog stage: SIM800 GPRS attach`). With no network, each call makes 5 attempts 5 s apart and ends with `GPRS connection failed after retries!`. Then Q1, Q3 and Q4 again. |
| Q7 | Gateway (ESP8266, then SIM800 if used): run with two nodes for 24 h. | Every node's Status reaches the server; commands reach the right node; keepalive holds; reconnects recover without manual action. In FULL debug the gateway prints `Gateway alive; waiting for LoRa frames. AS32 AUX=HIGH` every 5 s. |

## 10. Soak

| # | Step | Pass when |
|---|---|---|
| L1 | Production configuration and profile for 48 h: commands, sensor unplug/replug, network loss, history downloads, 20+ sleep cycles where relevant. | Every reset is explained by its boot log; data and commands recover each time; no healthy operation comes near the 30 s watchdog. |

## 11. Where the console output still differs from the Arduino

586 of the Arduino firmware's 592 message strings are printed by the port, at the
same debug level and in the same place. Modbus error codes use the Arduino
(ModbusMaster) numbers: 226 timeout, 224 wrong slave, 225 wrong function, 227 CRC
or malformed frame, 1-4 Modbus exceptions. The differences:

| Arduino | Port |
|---|---|
| `--- Network Status Check ---` block (6 strings) | Not printed by either firmware: the Arduino's `checkNetworkStatus()` is never called |
| No clock line | `Clock: 25 MHz HSE, 84 MHz SYSCLK` (or `HSI fallback`) after the banner |

## 12. Results

| Test | Date | Build / settings | Measured values | Result | Log file | Notes |
|---|---|---|---|---|---|---|
| N1 | | | | | | |
