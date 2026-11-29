# WIOT final power-mode copy

## Project handover 9 November 2026

Published on branch `feature/2026-11-09-project-handover` at `ca1d5af954f7079f790f4568b0e84d5c338bdd6a`.

Open [the offline handover index](Documentation/ProjectHandover/index.html) for
the system design and implementation report, source map, test results, flashing
manual, editable flowcharts and the narrated 4-minute 30-second walkthrough.

Software verification passed 199 Python tests, ten node host suites, eight
dashboard scripts and eighteen firmware builds. Record the physical results
with the manual's bench procedures. Previous index files are under
`backups/before_project_handover_20261109_152002`.

## Flashing and test manual 8 November 2026

Published branch `feature/2026-11-08-flashing-test-manual` at
`e508c6f99175f3d14823e44dd336cdadb9e1b8c6`.

The operator manual covers Arduino configuration and SWD programming for direct
Wi-Fi and SIM nodes, LoRa nodes 2 and 3, and either gateway modem. It includes
20 bench test groups, troubleshooting, recovery and a reusable test record.
The 25-page Word edition was rendered and visually checked. The procedures
state expected results for the tester to record.

- [Word operator manual](Documentation/FlashingAndTesting/WIOT_STM32_Flashing_and_Test_Manual_V1.0.docx)
- [Manual sources and verification](Documentation/FlashingAndTesting/README.md)

This is a documentation update. Firmware, local credentials and the selected
bench configuration were preserved. Replaced guide/index files are backed up
under `backups/before_flashing_manual_20261108_125824`.

## Documentation release 8 November 2026

Published branch `feature/2026-11-07-documentation-refresh` at
`9800acc33a5654aff64c4d3ee858292a0c83270f`.

The 7 November design edition describes independent WOR deadlines, overdue
Status priority with unavailable sensors, both gateway command subscriptions,
and OFF, LITE and FULL diagnostics. It includes 35 acceptance procedures.

- [Word design V1.2](Documentation/NodeSoftwareDesign/WIOT_STM32_Node_Software_Design_V1.2.docx)
- [Editable detailed flowcharts](Documentation/Flowcharts/output/pptx/WIOT_Project_Flowcharts_Editable_20261107.pptx)
- [Simple editable overview V2.1](Documentation/SystemOverview/output/WIOT_Software_Overview_Simple_v2.1.pptx)
- [Documentation verification](Documentation/Validation/DOCUMENTATION_REFRESH_20261107.md)

The locally edited Word document under the V1.0 filename is preserved. The
new V1.2 file sits beside it. All 35 public documentation files copied into
this folder match the verified Git tree. Word and PowerPoint rendering and
editability checks passed. Physical acceptance follows the feature test plans.

Previous documentation and local release notes are backed up under
`backups/before_documentation_refresh_20261108_124014`.

## Current release review — 4 November 2026

Published on `feature/2026-11-04-system-review` at
`c604aa6a5a49c61f86bada826a329dc600dac9f6`.

The Arduino STM32 gateway now subscribes to both the regional node command
wildcard and the regional broadcast topic. The branch also includes the earlier
fix that gives an overdue Status a turn when configured sensors stop responding.
The updated guides cover GOSTM routing, the two-node LoRa bench setup, WOR
scheduling, SPI telemetry history, and server behavior.

The local bench profile uses Company_1 / Region_1, node ID 3, sensor ID 3, WOR
with UART RX wake, SPI logging, all four sensor polls disabled, and FULL debug
with raw frame dumps disabled.

- [System review and bench guide](Documentation/Validation/WIOT_SYSTEM_REVIEW_20261104.md)
- [Arduino STM32 API reference](Node/IoT_Node_Encrypted/Documentation/Doxygen/html/index.html)
- [Arduino STM32 handoff](STM32_ARDUINO_AGENT_HANDOFF.md)

The release suite passed in the development checkout and this final folder
with the factory valve fixture. The gateway WOR, node WOR, direct SIM, and
direct Wi-Fi firmware profiles compiled. Doxygen generated the API reference
with zero warnings. Physical two-node acceptance remains open.

Files replaced in this review are backed up under
`backups/before_system_review_20261104_144304`.

## Latest release — OFF / LITE / FULL diagnostics

3 November 2026. Branch: `feature/2026-11-03-lite-debug`.
Commit: `1d4eb6cb030109ed1dee54e089024ed5ec9b6d1c`. Published to the private EgSA_IOT repository.

The original APP_ENABLE_DEBUG master switch is retained. With master true,
APP_DEBUG_LITE=true selects compact command/telemetry events and critical errors;
lite false selects full diagnostics. Master false remains completely silent.
Raw packet dumps require full mode. Rebuild and flash after changing settings.

Your final-folder master false is preserved. The new lite flag is true, so set
APP_ENABLE_DEBUG=true to enable LITE. Sensor selection, 20-second legacy sleep
setting and private files remain as before. All 20 public update files were
verified against the published tree, with only those four local settings kept.
Previous files are backed up under backups/before_lite_debug_20261103.

All eight flag combinations, LoRa wire parity, 30 SIM/Wi-Fi command cases,
65 configuration checks and the relevant power/flash/reset regressions passed.
The final configuration compiled in LITE using an override without editing your
master false: 91,512 program bytes and 34,636 static RAM bytes.

Guide: Node/IoT_Node_Encrypted/DEBUG_LOGGING_GUIDE.md.
Evidence: Documentation/Validation/LITE_DEBUG_VERIFICATION_20261103.md.
No hardware was flashed during verification. Earlier release notes follow.


## Latest release — professional diagnostics and launch debug switch

3 November 2026. Branch: `feature/2026-11-03-professional-debug-logging`.
Commit: `03a98258c689ee51dbca88f716ac1501bcad4db8`. Published to the private EgSA_IOT repository.

The Arduino STM32 node and gateway now use `APP_ENABLE_DEBUG` at the beginning
of `Node/IoT_Node_Encrypted/src/config/AppConfig.h`. True enables module/timestamp
logs; false removes diagnostic output/arguments and leaves the debug UART off.
`APP_DEBUG_RAW_FRAMES` adds optional encrypted/wire dumps when debug is true.
Current working settings are debug=true and raw=false for testing.

Command request/result, sample, telemetry, LoRa transport, flash history and
power events are documented in `Node/IoT_Node_Encrypted/DEBUG_LOGGING_GUIDE.md`.
Verification: `Documentation/Validation/DEBUG_LOGGING_VERIFICATION_20261103.md`.
The exact final-folder build passed: 110,496 program bytes, 34,636 static RAM
bytes. Host tests and silent node/gateway/SIM builds passed; hardware acceptance
steps are in the guide. Rebuild and flash after changing the macro.

All 41 changed public files match the verified development release, except
the three preserved bench configuration values (20-second legacy sleep setting,
TUF/HNDA disabled). Other sensor/power settings and private files are preserved.
Original public files are in `backups/before_debug_logging_20261103`.

Earlier release notes follow.


## Latest release — schedule-driven remote idle

5 October 2026. Branch: `feature/2026-10-05-remote-wake-app-schedule`.
Implementation commit: `ce99e24ef520c6d3243212eb7af5900193aae7d8`.
The implementation is pushed to the private EgSA_IOT repository and its remote
HEAD was verified. It retains the previous optional-ACK/Phase 2 release ancestry.
Verification commit: `bce10b2cf0d9feb9959919e19815045ef69e0a6c` (local).
Its publication is waiting for GitHub authentication; do not treat the report
commit as remotely verified until that pending push completes.

All verification is complete: both copies passed seven node host suites, both
remote policies, 158 Python tests, dashboard JavaScript checks, 45 policy and
eight valve guards. All 16 ARM profiles passed and remain below the reserved
EEPROM sector; all 155 power compatibility combinations matched expectations.
Both Doxygen outputs generated with zero warnings. Twenty-one changed/new
public files match the development release (bench header separately preserved).

In the Arduino STM32 AppConfig.h, APP_REMOTE_WAKE_USE_APP_SCHEDULE=true is now
enabled. With controller REMOTE_WAKE and the selected SIM/WiFi/LoRa NORMAL,
sampling follows SRATE and Status follows STRAN independently. Ordinary server
commands execute/reply and return to idle when work finishes. Explicit WAKE
still requests a timed ACTIVE lease. False restores the legacy fixed-interval
remote cycle; all other controller profiles are unchanged.

This is reachable CPU Sleep, not Stop/Standby. Brief UART/SysTick, MQTT and
foreground watchdog maintenance continues. No server/schema/pin/alternate-port
updates are needed. Your remote/SIM, four-sensor, node identity and working
50-ms valve settings are preserved; only new scheduling macro/docs/guard entries
were patched into the existing bench header. Private AppSecrets.h, AppConfig.cpp
and server node_config.json are not overwritten. Live databases are untouched.

Read Node/IoT_Node_Encrypted/REMOTE_WAKE_APP_SCHEDULE_GUIDE.md for configuration
and individual bench tests. Validation evidence is in
Documentation/Validation/REMOTE_WAKE_APP_SCHEDULE_VERIFICATION_20261005.md.
Original public files and this metadata are backed up in
backups/before_remote_wake_app_schedule_20261005. Rebuild and flash the final
Arduino sketch to use the new policy; no hardware was flashed by these tests.

## Latest release — optional command ACK replies

5 October 2026. Branch: `feature/2026-10-05-configurable-command-acks`.
Commit: `03f973dcf450d41d8e05a713d7963ebe7548f474`.
Pushed to the private EgSA_IOT repository; remote HEAD was verified identical.
This branch retains the previous Phase 2 release and all earlier changes.

The Arduino STM32 `src/config/AppConfig.h` now has
`APP_ENABLE_COMMAND_ACK_REPLIES` near the beginning, defaulting to true. False
suppresses automatic action-command success/rejection Telemetry replies for
SIM, WiFi and LoRa sensor nodes. Command execution, safety/duplicate checks,
WAKE leases, periodic Status and transport handshakes remain unchanged.
GOSTM always returns its explicitly requested telemetry. Rebuild and flash
after changing the setting. Silent actions cannot be confirmed by the server;
the existing command journal normally reaches Outcome unknown.

Sixteen changed/new public files were copied and verified. The existing bench
sensor/address, identity, network, watchdog, power and valve settings were
preserved; only the new enabled ACK setting was added to the local AppConfig.
Seven private/runtime files retain their pre-update hashes; tests did not
create a live command journal. No ESP32, CubeIDE, server source or schema changes.

Both copies passed all seven node host suites, 158 Python tests, all dashboard
JavaScript checks, 42 policy guards and eight valve guards. Actual SIM/WiFi
callback tests pass with ACKs disabled, including rejection/no-reply paths.
All 13 standard ARM profiles and three additional ACK-off SIM/WiFi/LoRa builds
passed, with all four sensors included and flash ends below `0x08020000`.
Doxygen was regenerated in both copies with zero warnings and the new guide.
No hardware upload, live broker/server, RS485 port or coil test was performed.

- Configuration / step-by-step tests: [ACK guide](Node/IoT_Node_Encrypted/COMMAND_ACK_CONFIG_USER_GUIDE.md).
- Results / limitations: [ACK verification](Documentation/Validation/COMMAND_ACK_CONFIG_VERIFICATION.md).
- Local evidence: `Documentation/Validation/AckConfigEvidence_20261005`.
- Recoverable public-file/metadata backup: `backups/before_configurable_command_acks_20261005`.
- Standard build outputs: `Documentation/FirmwareBuild_20261004`.
- Separate ACK-off outputs: `Documentation/FirmwareBuildAckConfig_20261005`.

Generated logs, binaries, API output and local bench/private settings are not
Git source deliverables. Compiler fixture binaries are not commissioning
specifications and must not be flashed as production valve configurations.

## Previous release — command lifecycle Phase 2

5 October 2026. Development branch:
`feature/2026-10-05-command-lifecycle-phase2`.
Based on `353b70e783519af637b722b0ee4807221c0d55d4`.
Commit: `7f6a69d784391896d6b840801711704757f2e60c`.
Pushed successfully to the private EgSA_IOT repository; remote HEAD matches.

Seventeen public files were copied and hash-verified, with replaced baseline
files backed up before changes. All commands now
have request IDs and journal/audit tracking; rate retries are bounded and newer
desired values supersede old pending work. An eight-entry RAM-only STM32 cache
suppresses repeated ordinary command effects. Broker receipt is not execution.
No protobuf, pin, private configuration, ESP32 or CubeIDE changes.

The final-folder regression has passed: 98 server + 54 simulator + 6 contract
Python tests, all seven node host suites, 39 policy guards, eight valve guards
and five JavaScript suites. All 13 ARM profiles freshly passed with every flash
load below 0x08020000. Doxygen regenerated with zero warnings in both copies.
No hardware upload, coil actuation or live broker test has been performed.

- Guide / per-feature bench tests: [Command Phase 2 guide](Documentation/Validation/COMMAND_PHASE2_USER_GUIDE.md).
- Results / limits: [Phase 2 verification](Documentation/Validation/COMMAND_PHASE2_VERIFICATION.md).
- Local evidence: `Documentation/Validation/Phase2Evidence_20261005`.
- Public-file/metadata backup: `backups/before_command_lifecycle_phase2_20261005`.

Eight protected configuration/runtime files retained their hashes through
copying, builds and tests. Private settings and live databases were excluded
from copying. The new
command_lifecycle.db is created on first journal use; pending_commands.db is
read-only imported once and kept intact. Stop the server before deployment;
keep both DBs for recovery and reconcile pending intents before any rollback.

This completes Phase 2 only. Calendar quality/storage, authenticated framing,
durable sensor delivery and deployment/session work remain later stages.
The node duplicate guard is eight entries in RAM, not persistent anti-replay.
Supersession cannot cancel packets already submitted. Valve acceptance proves
the software action, not measured physical position. Compile-only valve test
binaries must not be uploaded to a connected valve.

## Prior retained release — server validation Phase 1

Updated on 4 October 2026 from branch
`feature/2026-10-04-server-validation-phase1`, commit
`353b70e783519af637b722b0ee4807221c0d55d4`.
The new branch was pushed successfully to the private EgSA_IOT repository.
It retains the complete preceding release, including the TB6612FNG valve.

Thirteen public files were copied and hash-verified against the development
checkout. The server now isolates diagnostics, restricts shared broker controls
to EgSA_Supervisor, escapes dynamic UI text, validates exact MQTT topics and
measurements, protects tenant DB identities and waits for successful SUBACK.
No STM32/ESP32/CubeIDE firmware or protobuf changes. Existing private settings,
all four sensors, node ID 2, normal SIM, 30-second WDT, 10 + 10 recovery,
power policies and inhibited valve commissioning settings remain unchanged.

The final-folder full regression passed: 78 server + 54 simulator + 6
release-contract Python tests (138 total), all seven node host suites,
39 power/network policy guards, eight valve guards and four JavaScript suites.
The real tenant preflight was read-only and found no collision/ownership issue.
No live DB migration, network broker test, firmware upload or coil actuation.
Three private files and four runtime SQLite DB files retained their hashes
through copying and final-folder testing.

- Operator guide and individual tests: [Server Phase 1 guide](Documentation/Validation/SERVER_PHASE1_USER_GUIDE.md).
- Verification/limits: [Phase 1 verification](Documentation/Validation/SERVER_PHASE1_VERIFICATION.md).
- Local evidence: `Documentation/Validation/Phase1Evidence_20261004`.
- Public-file/metadata rollback backup: `backups/before_server_validation_phase1_20261004`.

Restart the server normally, log in as EgSA_Supervisor, enter the private AES
key in Configuration and explicitly Connect. Keys are no longer retained in
browser storage; loading a page no longer restarts shared MQTT. Company admins
keep their node commands but cannot connect/disconnect shared ingestion or
download its global log. Wait for subscription readiness, not only CONNACK.

This is Phase 1, not completion of the whole validation roadmap. Authenticated
commands, calendar finalization, durable storage/delivery and remaining
deployment/session/CSRF work still require the later designs and acceptance gates.

## Prior retained release — TB6612FNG latching valve

Updated on 4 October 2026 from branch
`feature/2026-10-04-tb6612-latching-valve`, commit
`24b538846340d4d59c495b16004dd818d46f5e5f`.
This release retains the preceding power-mode/reference/network-recovery work.

The Arduino STM32 driver uses PB9/AIN1, PB15/AIN2 and the existing PC13/STBY.
The bridge is disabled between timed reverse-polarity pulses. Status and
Telemetry report commanded OFF/0, commanded ON/1, Unknown/2 or Fault/3;
there is no physical position feedback. Valve replies are correlated, and
dispatched queued valve requests are not automatically republished after a
missing ACK. ESP32 and STM32CubeIDE were not modified.

Actuation is deliberately INHIBITED: opening/closing times are zero and
polarity confirmation is false. Obtain supplier settings and complete the
disconnected-coil scope checks before activating it. LoRa AUX shares PC13,
so LoRa/gateway profiles inhibit this valve implementation. Do not connect
STBY to the shared AUX wiring.

- Wiring, configuration and physical tests: [Latching Valve User Guide](Node/IoT_Node_Encrypted/LATCHING_VALVE_USER_GUIDE.md).
- Results and remaining limits: [Valve Verification Report](Node/IoT_Node_Encrypted/LATCHING_VALVE_VERIFICATION.md).
- Evidence logs: `Documentation/ValveVerification_20261004`.
- Replaced sources/metadata: `backups/before_latching_valve_20261004`.

All 13 ARM profiles passed with all four sensor drivers and flash-sector
boundary checks. The full final-folder regression suite passed: 51 server,
54 simulator and 6 release-contract Python tests, all node host/configuration
suites and three JavaScript suites. The 155 power-policy combinations remain
15 accepted/140 rejected. Doxygen was regenerated with zero warnings.
The 60/80 ms valve-test build settings are synthetic compile fixtures, NOT
supplier-approved settings: never upload those fixture binaries. No physical
controller, coil, live broker or production database was used for these checks.

Thirty-nine changed/new public files were verified against the development
checkout, excluding the intentional AppConfig.h bench overrides. Comparing
AppConfig.h against its pre-update backup shows only the new valve settings
and output policy changes. Node ID 2, all four sensor enables/addresses, normal
SIM, 30-second WDT and 10 + 10 network recovery remain preserved. All three
private files still hash-match the original working-folder copies; none were
committed. Generated documentation/build outputs are local deliverables only.

The earlier GitHub authentication failure was subsequently resolved by the
user. The valve release and earlier branches were pushed; the latest release
identity and successful push are recorded above.

## Previous documentation update — historical record

The 10-page consolidated power-mode reference was added on 4 October 2026.
It covers NORMAL, RTC_PERIODIC, REMOTE_WAKE, RTC_QUEUED and LORA_WOR_STOP;
all 15 practical node/gateway recipes; unsupported combinations; timers/pins;
server wake/queue behavior; and physical acceptance tests. REMOTE_WAKE is the
implemented controller CPU-Sleep profile with the selected modem NORMAL.

Actual-header preprocessing passed all 155 combinations from both the
development checkout and this final copy: 15 accepted and 140 rejected.
Every final PDF page was rendered and visually reviewed. Seven new reference,
tooling and verification files were copied and hash-checked. The node README
and release guide link to the reference. All firmware and server runtime
sources, AppConfig.h overrides and three private files are unchanged.

This is a documentation-only commit, not a new firmware binary. Previous
README, release guide and metadata are recoverable in
`backups/before_power_mode_reference_20261004`. No live broker, RF hardware or
power-current test was performed; see the reference's acceptance checklist.

The new branch retains every preceding release feature. Its GitHub push was
attempted but failed because Git could not obtain a username non-interactively.
The local branch/commit are saved; sign in before retrying the push below.

## Release identity and retained firmware

Created on 2026-10-01; updated on 2026-10-04 with two-stage network recovery,
the 30-second global watchdog and the consolidated power-mode reference.
Retains the complete-release audit, current
Doxygen, command validation and simulator packaging, plus all previous features:

- Branch: `feature/2026-10-04-server-validation-phase1`
- Commit: `353b70e783519af637b722b0ee4807221c0d55d4`
- Previous power-mode reference: `cd385207081ca9172e36450f467e2fdd5015a069`
- Firmware baseline / previous network-recovery commit: `48e5e4b468e6e628feae1ad7ce14fe1942402b3d`
- Previous complete-release commit: `2ecb3e7761080cf0720c7b9f5b59dc8b99658929`
- Previous local release: `bc28a55ce542635d72755a725fac72141560f588`
- Previous published base: `9880ef73834c07d7c4cee24d7fa52735210d20a3`
- Arduino sketch: `Node/IoT_Node_Encrypted/IoT_Node_Encrypted.ino`
- Server: `Server/WIOT-Server-Web v1.31 - Fixed Sensor Readings in Dashboard/server_web.py`
- Configuration and testing: [New Power Modes User Guide](Node/IoT_Node_Encrypted/NEW_POWER_MODES_USER_GUIDE.md)
- Consolidated modes / all combinations: [Power Modes Reference](Documentation/PowerModes/WIOT_Power_Modes_Reference.md) and [printable PDF](Documentation/PowerModes/output/pdf/WIOT_Power_Modes_Reference.pdf)
- Failed sensor replies: [Zero Readings and Bench Tests](Node/IoT_Node_Encrypted/SENSOR_UNAVAILABLE_ZERO_GUIDE.md)
- WDT count: [Reset Counter and Bench Tests](Node/IoT_Node_Encrypted/WDT_RESET_COUNTER_GUIDE.md)
- Network recovery: [10 + 10 Retry, Reset Pins and Bench Tests](Node/IoT_Node_Encrypted/NETWORK_RECOVERY_USER_GUIDE.md)
- SIM transport/commands: [Recovery and Priority Bench Tests](Node/IoT_Node_Encrypted/SIM_MQTT_COMMAND_PRIORITY_FIX_GUIDE.md)
- Complete package / setup: [Release Guide](RELEASE_GUIDE.md)
- Audit findings / verification: [Release Audit](RELEASE_AUDIT_20261003.md)
- Generated API reference: [Doxygen HTML](Node/IoT_Node_Encrypted/Documentation/Doxygen/html/index.html)

This is a standalone source snapshot, not a Git checkout. It includes the
tracked project files, with ESP32 and STM32CubeIDE unchanged from that release.
Your original working folder has not been overwritten.

The existing local Arduino `AppConfig.cpp` and `AppSecrets.h`, and the server's
`node_config.json`, were copied from your working folder without changing them.
**This folder contains private configuration. Do not upload or share it as a
whole.** Its path is locally excluded from the parent Git repository.

Runtime databases, logs, Python environments, caches and generated build
outputs were not copied. The server starts with fresh databases; your existing
history remains in the original server folder. Set the same server password,
Flask secret and encryption environment variables as your working installation
before its first start. No `.env` file existed in the original server folder
to copy.

NORMAL remains the default. Select a new profile in the copied
`Node/IoT_Node_Encrypted/src/config/AppConfig.h`, follow the node/gateway setup
in the guide, and complete the physical bench tests before deployment.

The sensor update replaces failed polling groups with zero values and false
validity flags; successful sensors keep reporting. Supmea's saved consumption
baseline/history is retained. Reflash the Arduino node, restart the server,
and hard-refresh the browser. Backups of replaced files are in
`backups/before_zero_unavailable_1d40b772891e4cfea837ad3d18aebcff`.

The WDT update appends `wdt_reset_count` to Status (tag 35) and Telemetry
(tag 44), persists IWDG resets at EEPROM bytes 192–211, and displays/stores the
value on the server. Normal reboots and successful scheduled sleep/wake cycles
do not increment it. Your existing four-sensor enable settings and private
configuration were preserved. Previous files are recoverable in
`backups/before_wdt_counter_a4d53c4c6e714486a110f52018d14538`.

The MQTT update removes the raw-AT publisher, fixes the SIM800 quick-send
response mismatch, validates actual driver write counts, and prioritizes
command reception/replies over routine sampling/uploads. Sensor reads are
staged one per foreground pass, with command servicing in Modbus receive gaps.
Idle hooks do not feed IWDG or replace sensor diagnostic stages. Protocol,
RTC calculations, existing power modes and WDT count remain unchanged.
Thirty-four changed/new files were hash-verified after copying; private files
and AppConfig.h were preserved. Replaced files and this previous metadata are
recoverable in `backups/before_sim_mqtt_priority_b1d9f0a627d04343aed3dcfb6d563cd2`.

Verification: all 11 STM32 normal/power/gateway compile profiles passed with
all four drivers and EEPROM-sector overlap checks. This final folder also
passed a fresh normal-SIM build using its private configuration. Ten new MQTT
host scenarios, three actual ModbusMaster scenarios, the actual PubSubClient
wire/120-second keepalive test, 47 Python tests, 11 watchdog-counter scenarios,
four sensor-availability profiles, 16 RTC/Supmea scenarios, 28 configuration
checks, remote-wake host tests and dashboard/WAKE JavaScript tests passed.
The node host suites were rerun from this final folder. Simulated-hardware
tests do not confirm physical cellular delivery; complete the guide's bench
tests before deployment. Existing third-party host compiler warnings remain.

## Complete-release verification

All 1,870 tracked files are present in this final copy, with no unexpected
content differences. Local AppConfig.h policy overrides are intentional; its
macros and the private configuration files were preserved. ESP32 and CubeIDE
were not updated. The development checkout is clean after the release commit.

The final pass verified all 11 ARM firmware profiles and their EEPROM boundaries,
107 Python tests (54 simulator, 47 server, 6 release-contract), node host suites,
28 configuration checks, both JavaScript suites and Doxygen with zero warnings.
All server/simulator Python source trees also passed syntax compilation. All
three Windows simulator EXEs were generated under their respective `dist`
folders. The multi-sensor EXE accepted the new `stm32_four_sensor_config.json`:
TUF 1, Supmea 2, HNDA 3, Sondas 4 at 9600 N81; change COM3 to your adapter.

The public MQTT example now has correct case. Oversized rate/RTC commands are
rejected before conversion. No live broker or physical controller was used
for these checks; complete the audit report's hardware acceptance tests.

Local verification records are in `Documentation/ReleaseVerification_20261003`.
Earlier public files and metadata are recoverable in
`backups/before_complete_release_audit_b1fe57183676424f886cdc688c918da0`.
Generated EXEs/API output and private files are local deliverables, not Git
source files. The branch contains sources, templates, documentation and build
recipes for rebuilding them.

GitHub publication is pending: the 2026-10-03 push of this complete-release branch
failed because Git could not obtain a GitHub username non-interactively.
The commit and branch are saved in the managed development worktree; sign in
to GitHub before retrying the push. No credentials were added to the release.

Development Git checkout: `C:/Users/Selim/.codex/worktrees/stm32-doxygen-docs/WIOT`.
After signing in, retry from an interactive terminal:

```powershell
git -C 'C:/Users/Selim/.codex/worktrees/stm32-doxygen-docs/WIOT' push -u origin feature/2026-10-04-tb6612-latching-valve
```

## 4 October 2026 — network recovery release

The production watchdog default is now `APP_WATCHDOG_TIMEOUT_US=30000000UL`.
`APP_NETWORK_RETRIES_PER_STAGE=10U` replaces the old whole-batch failure setting.
Ten returned SIM/Wi-Fi network failures reset only the active modem RST; ten
further failures pulse modem RST and request a fast IWDG controller reset.
Network success clears both stages. A non-returning modem or other function
still triggers global IWDG at roughly 30 seconds, even before ten attempts.
MQTT broker errors alone are not counted as network failures.

SIM uses PB0 open-drain, LOW for 250 ms then released. ESP uses the existing
PB8 reset and PB7 enable handling. Both reset at IP startup. Lost SIM GPRS now
re-enters network recovery. Queued command replies survive modem-only recovery;
pending routine Status is dropped. Deliberate IWDG recovery increments the
existing reset counter; resetting only a modem does not.

All 1,876 tracked release files are present. The 29 changed/new public files
were checked against the development checkout, excluding intentional local
`AppConfig.h` overrides. Existing sensor enables/addresses, node/sensor identity,
power policy and private files were preserved. ESP32, CubeIDE, server, schemas
and simulator behavior were not changed. The development checkout is clean.
The full inventory comparison also preserved twelve pre-existing line-ending
differences and one local guide-heading edit; no unrelated source edits were
overwritten.

Passed from this final folder: 11 actual connection-recovery host scenarios,
18 MQTT/transport host scenarios, real PubSubClient and three Modbus scenarios,
32 real-configuration checks plus production-default assertions, watchdog
counter, RTC/Supmea, sensor availability, remote wake, 107 Python regression
tests and both JavaScript suites. Doxygen was regenerated with zero warnings.
All eleven ARM profiles passed with EEPROM-sector boundary checks after the
build-environment recovery described below. Hardware reset wiring, AT firmware
timing and real network delivery remain bench tests.
Existing third-party host compiler warnings remain, unrelated to this update.

Current records are in `Documentation/ReleaseVerification_20261004`.
Four current ARM profiles passed before RTC/Wi-Fi compilation exhausted C: disk
space. Only the generated compiler-output directory was relocated to
`Documentation/FirmwareBuild_20261004`; earlier build logs are preserved in the
verification folder. All remaining profiles then passed there with compiler
temporary files and new compiler caches on D:, without deleting user data or
changing firmware. Verification logs collectively confirm all eleven profiles:
`build-first-four-and-disk-failure.log`, `build-rtc-and-queued-wifi.log` and
`build-last-four.log`. The logged early failure is disk-space exhaustion, not a
remaining code error; the interrupted retry was rerun successfully.
Files replaced by this update and the preceding metadata are recoverable in
`backups/before_network_retry_reset_32622029eba546fbb3b29680cf1a2230`.

The 4 October push also failed: Git could not obtain a password with interaction
disabled. The commit/branch are saved locally. Authenticate GitHub and retry the
command above; no credential or repository-visibility changes were made.
