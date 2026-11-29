# Network recovery release verification — 4 October 2026

Commit: `48e5e4b468e6e628feae1ad7ce14fe1942402b3d`

Branch: `feature/2026-10-04-network-retry-reset`

The Arduino STM32 final working folder is updated. Existing private settings,
sensor switches/addresses, node identity and power choices are preserved.
ESP32, CubeIDE, server, simulator behavior and protobuf schema are unchanged.
The development checkout is clean. GitHub publication is pending authentication.

## Checks completed

- All eleven ARM firmware profiles below compiled and passed reserved-EEPROM
  boundary checks with all four sensor driver switches enabled.
- Eleven connection-recovery scenarios exercise actual SIM and Wi-Fi connection
  functions: 10 + 10 failure limits, registration/GPRS failures, success clearing
  either stage, custom limits and compiled/saved Wi-Fi credential ordering.
- Eighteen MQTT host scenarios include GPIO reset behavior, SIM open drain,
  command-queue retention, lost GPRS reconnect and broker-only failures.
- Actual PubSubClient wire/keepalive tests and three Modbus callback cases passed.
- Thirty-two real AppConfig policy checks plus 30-second/10-retry default
  assertions passed. Counter, RTC/Supmea, sensor validity and remote-wake suites
  passed without changing their production behavior.
- All 107 Python regression tests and both dashboard JavaScript suites passed.
- Doxygen HTML/XML was regenerated with zero warnings. Existing third-party
  host compiler warnings are recorded in `verification.log`.
- All 1,876 tracked files exist in the final copy. Changed public content matches
  the commit, apart from preserved local AppConfig overrides. Twelve older
  line-ending-only differences and a local guide-title edit were not overwritten.

| Profile | Flash load end | Result |
| --- | --- | --- |
| normal-sim | 0x08014F28 | PASS |
| remote-sim | 0x08015350 | PASS |
| remote-wifi | 0x08014CE8 | PASS |
| remote-lora | 0x0801527C | PASS |
| rtc-wifi | 0x08015834 | PASS |
| rtc-lora | 0x08015CC8 | PASS |
| queued-wifi | 0x0801592C | PASS |
| queued-lora | 0x08015DC0 | PASS |
| wor-lora | 0x08015E00 | PASS |
| gateway-wifi | 0x0800E134 | PASS |
| gateway-wor | 0x0800E1A4 | PASS |

Every load end is below reserved EEPROM sector 0x08020000.

## Build environment and logs

C: ran out of space during the first RTC/Wi-Fi compilation. Only the generated
955-MB compiler-output tree was moved to `Documentation/FirmwareBuild_20261004`
on D:. Completed builds were retained; failed/interrupted profiles were rerun.
New compiler temporary files and caches were directed to D: in scoped process
environment settings, restored afterwards. No user source/data was deleted,
and no Arduino installation or global configuration was modified.

The current passes are recorded across:

- `build-first-four-and-disk-failure.log`: first four passes and the initial
  storage failure.
- `build-rtc-and-queued-wifi.log`: RTC/Wi-Fi, RTC/LoRa and queued Wi-Fi passes.
- `build-last-four.log`: remaining four passes, successful runner exit.
- `verification.log`: complete host/Python/JavaScript regression run.
- `doxygen-warnings.log`: empty, confirming zero documentation warnings.

## Physical acceptance still required

No controller was flashed, no live broker/server was started, and no real COM
port was opened for these checks. Test PB0/PB8 reset pulses, SIM supply/reset
voltage compatibility, modem reboot, stage-one and stage-two recovery, success
clearing, watchdog timing and correlated server ACKs on the real hardware.

Use `Node/IoT_Node_Encrypted/NETWORK_RECOVERY_USER_GUIDE.md`. A modem call that
does not return before nominal 30 seconds triggers global watchdog recovery
before the retry budgets finish; no blind driver watchdog feeds were added.
