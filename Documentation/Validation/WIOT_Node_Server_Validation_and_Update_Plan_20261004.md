# WIOT node and server — validation and proposed update plan

Date: 4 October 2026. Baseline: `24b538846340d4d59c495b16004dd818d46f5e5f`
on `feature/2026-10-04-tb6612-latching-valve`.
Status: **review and proposal only; no runtime fixes implemented by this review**.

## 1. Executive conclusion

The current STM32 Arduino node/server is a functional bench baseline with
substantial regression coverage. The existing automated checks pass. However,
passing those checks does not establish production readiness: additional
isolated probes reproduced server defects, and source review identified
command-security, calendar-reporting, delivery and persistence limitations.

Recommended order: repair server correctness/isolation first; complete command
tracking and calendar accounting next; implement the approved durable-storage
and security design; then add operational monitoring and deployment automation.
Do not activate a water valve on an untrusted/public command channel or certify
calendar consumption as exact before the relevant acceptance gates pass.

Keep the current module architecture. No ESP32/CubeIDE port update, pin remap,
watchdog-timeout change, live database migration or firmware upload is proposed
without separate approval and verification.

## 2. What was validated

Reviewed the actual final folder and the clean development checkout, including
sensor decoding/mapping, RTC/Supmea accumulation, global watchdog/network
recovery, power modes, MQTT priority, LoRa/gateway delivery, TB6612FNG control,
protobuf contracts, server ingestion, command queue, authentication/companies,
Socket.IO, dashboards, storage and packaging.

Compared 178 tracked node/server files. Eight byte-level differences were
explained: six line-ending-only differences, the pre-existing guide heading
`guided` instead of `guide`, and intentional final-folder AppConfig.h bench
overrides. No missing tracked node/server files were found. Private secret
contents were not inspected or copied into this report.

| Evidence | Result | Important limit |
| --- | --- | --- |
| Fresh `Validate-Release.ps1` run from final folder | Passed | Host/mock tests; not a live cellular/RF test. |
| Python regression suites | 51 server + 54 simulator + 6 release-contract tests passed | 111 Python tests in total. |
| Node host regression suites | Valve, MQTT/transport, network recovery, WDT counter, sensor availability, RTC/Supmea and power/commands passed | Includes actual production source with peripheral fakes. |
| Configuration checks | 39 combined policy checks and 8 valve checks passed | Rejected configurations are intentional. |
| Fresh full power-combination preprocessing | 155 passed: 15 accepted, 140 rejected | Compiler-policy validation, not measured sleep current. |
| Dashboard JavaScript | Sensor, WAKE and valve suites passed | Not exhaustive browser/security coverage. |
| ARM build evidence for this unchanged baseline | 13 profiles passed; every flash load below 0x08020000 | Reviewed the existing 4 October build log; did not rerun all ARM builds in this review. |
| Doxygen evidence | Existing generated output has zero warnings | Documentation completeness is not runtime correctness. |
| New isolated server probes | Reproduced nine problems listed below | Temporary databases, fake credentials and mocked MQTT only. |
| New actual RTC host probe | Estimated quality changed from 3 to 1 after next normal sample | Reproduced using unchanged RTC/accumulator source. |

No live MQTT broker, production database, hardware, power-current measurement,
coil actuation or firmware flashing was used. Existing third-party warnings
in ModbusMaster/PubSubClient remain; no warning was hidden.

Local evidence beside this report:
[probe observations](isolated-probe-observations-20261004.json) and
[fresh regression transcript](regression-verification-20261004.log).
Probe observations are audit evidence, not implemented regression fixes.

## 3. Features that should be retained

- Four independent sensor enable macros and configurable Modbus addresses.
- TUF low-word-first and Supmea high-word-first decoding, bounded requests,
  retry policy, zero/invalid replacement for failed reading groups.
- Both flow meters in the schema, HNDA/Sondas fields and calibrated-voltage path.
- Trusted-RTC handling, Supmea cumulative-forward consumption and quality flags.
- Nominal 30-second global IWDG, diagnostic stages, persistent reset counter,
  modem reset after 10 returned network failures and MCU/modem recovery after 10 more.
- Command reception/replies ahead of ordinary acquisition/publication, including
  receive servicing in Modbus wait gaps and a bounded reply queue.
- All existing normal/periodic/remote/queued/WOR policies and rejected pairings.
- Correlated WAKE/VALVE replies, expiry-aware queued commands, no automatic
  re-publication of dispatched WAKE/VALVE requests after a missing ACK.
- Valve commissioning inhibit, timer cutoff, Unknown/Fault handling, retained
  completed-command state and explicit lack of physical position feedback.

These are strengths of the baseline, not claims that all physical devices or
modem firmware combinations have passed acceptance.

## 4. Confirmed server findings

Priority meanings: P0 = address before untrusted/multi-company actuator
deployment; P1 = correctness/reliability fix before field acceptance;
P2 = maintainability/operations improvement. These are engineering priorities,
not a formal penetration-test rating.

| ID | Priority | Finding and reproduction | Proposed correction |
| --- | --- | --- | --- |
| S01 | P0 | `log_event()` and `client_log` broadcast `system_log` without a company room. Company B's authenticated socket received Company A's diagnostic marker. Company admins can also download the shared `system.log`. | Scope tenant diagnostics and exports; make infrastructure/raw logs supervisor-only; redact credentials/keys/payload dumps. Keep intended supervisor access. |
| S02 | P0 | A client-supplied harmless HTML marker was rebroadcast unchanged. `app.js` line 813 appends that text with `innerHTML`; other tables interpolate usernames/company/details similarly. This is an HTML-injection/XSS path. No executable attack was run. | Render untrusted data with text nodes/textContent; audit all DOM insertion points; validate and bound client logs; add restrictive browser security headers. |
| S03 | P0 | `api_connect` accepted Company A's admin requesting Company B's subscription (HTTP 200). One global `mqtt_client` means a connect/disconnect action can replace service for every company. | Use a server-owned broker lifecycle restricted to infrastructure administrators, or explicitly isolated per-tenant clients. UI company filtering must not restart global ingestion. |
| S04 | P0 | `safe_company_name('Audit Space')` and `safe_company_name('Audit_Space')` produce the same DB path, while company creation permits both. | Use immutable tenant IDs with unique DB identity; keep display names separate; validate MQTT topic IDs; preflight collisions and preserve both tenants during migration. |
| S05 | P1 | A Telemetry packet on `EgSA/AuditStatusCompany/7/Telemetry` was saved as Status: the parser searches the whole topic for the substring `status`. | Validate exact root/segment count/company/node and route solely by the final supported suffix; keep broadcast routing separate. |
| S06 | P1 | With `save_message` returning false, ingestion still emitted the live snapshot and dispatched queued work. Live view and durable history can diverge without an explicit storage status. | Track durable vs live-only receipt, retry/spool safely, alert on DB failure and never claim successful storage prematurely. Do not make urgent authorized valve-close delivery depend on the historical-data DB; give command audit its own defined failure policy. |
| S07 | P1 | An unacknowledged queued SRATE request was claimed at three successive awake windows (IDs 1001/1001/1001), blocking a newer VALVE request 1002. | Define per-node ordering, bounded retry and supersession for old desired-value commands. Prevent stale updates from overriding newer settings; prioritize approved critical commands without replaying stale valve actions. |
| S08 | P1 | A Status with NaN flow reached the live dashboard payload. Protobuf parsing alone is not measurement validation. | Validate finite numbers, units, IDs, masks, supported enums, time bounds and configured physical limits before persistence/JSON/UI; quarantine bad packets without disconnecting healthy nodes. |
| S09 | P1 | MQTT remained `connected=True` when `subscribe()` returned error 4. Readiness is announced without checking SUBACK. | Separate socket/broker connection from subscription readiness; check immediate errors and actual granted SUBACK results; reconnect/backoff on failure. |

Source anchors in the final copy: server `server_web.py` lines 95, 104, 137,
824, 855, 884, 1290, 1386 and 1750; `mqtt_impl.py` lines 324–367;
`command_queue.py` claim/order logic; dashboard `static/js/app.js` line 813.

### Additional server hardening needs

Explicit CSRF/origin controls, bounded requests/login throttling, session
revocation after user deletion/password/role changes, stable environment-held
Flask secret, authorized socket room changes when monitoring company switches,
and consistent API validation/error codes should be added. The tested defaults
were Secure=false, SameSite=None, HttpOnly=true and no MAX_CONTENT_LENGTH.
This is not a claim that HttpOnly is absent. Current launch binds localhost
with Werkzeug; exposure through any proxy/network changes the threat model.
Flask and Flask-SocketIO document these controls and the risks of wildcard
origins. [Flask security](https://flask.palletsprojects.com/en/stable/web-security/),
[Socket.IO origin controls](https://flask-socketio.readthedocs.io/en/latest/deployment.html#cross-origin-controls).

Do not treat an accepted `publish()` call as PUBACK or node execution. Preserve
its message ID and use publish-completion callbacks asynchronously; never
block waiting for PUBACK inside Paho's receive callback. The upstream client
explicitly distinguishes publish submission from transmission completion.
[Paho client reference](https://eclipse.dev/paho/files/paho.mqtt.python/html/client.html).

## 5. Node and cross-component findings

### N01 — command authenticity and replay protection (P0)

Current wire framing is AES-CBC with no authentication tag; the node's IV uses
timers/counter/address rather than a secure random source. Current MQTT uses
plain TCP/1883 without broker credentials in these code paths. Request IDs
correlate responses but ordinary commands have no general replay/expiry gate.
Same-target valve idempotence is useful, but an old OPEN replay after a newer
CLOSE can still actuate OPEN. A private Git repository does not secure MQTT.

Design a versioned authenticated envelope, separate per-device keys/key IDs,
bound node/company/message direction, explicit freshness and duplicate handling.
Use a reviewed AEAD implementation, benchmarked on F401, with a reboot-safe
nonce/counter strategy; do not improvise randomness from timers. GCM is one
standardized AEAD option, not an instruction to select it without checking
nonce/storage requirements and memory cost. [NIST SP 800-38D](https://csrc.nist.gov/pubs/sp/800/38/d/final).
Add broker authentication/ACLs and TLS where the installed modem AT firmware
supports verified certificates. Keep end-to-end authentication for LoRa too.
If SIM/ESP AT TLS is unsuitable, decide a supported transport upgrade rather
than disabling certificate verification. Reject unauthenticated actuator
commands in production; restrict any legacy compatibility to a controlled bench.

### N02 — codec validation and negative tests (P1)

`PacketCodec.cpp` calculates ciphertext length but does not explicitly reject
lengths not divisible by 16 before AESLib decryption. Its installed AES library
processes whole blocks then calculates padding using the supplied size. This
is a source-confirmed validation gap, not a demonstrated MCU memory exploit.
The server also accepts a zero-padding fallback after invalid PKCS7.

Define one strict framing/padding contract; reject truncated, oversized,
misaligned, bad-version/bad-tag/bad-padding and semantically invalid commands
before effects. Add actual node-codec/server interoperability vectors and
parser fuzz tests. Existing schema/tag checks do not cover these adversarial paths.

### N03 — Supmea quality and completed-period accounting (P1)

The host probe crossed New Year then sampled again: quality 3 (Estimated)
became 1 (Valid), while the bucket retained estimated liters. Introduce
per-day/month/year quality that remains conservative for the affected bucket.
Counter reset, time correction and missing-baseline quality need equally clear rules.

At a boundary, the node allocates only the current-period share and replaces
the old bucket. There is no completed-period payload. The server stores received
snapshots, not the missing final share of the preceding period. For example,
20 liters across 23:50–00:10 is estimated as 10 liters in each day, but the old
day's last uploaded value does not receive its final 10 liters. Long sleep or
an outage makes this significant. This follows the current node/server code;
it was not a physical meter measurement.

Choose an explicit accounting authority: preferably node finalized-period
records with stable keys/quality and durable retransmission, or a separate
server reconstruction from trusted cumulative samples. Do not add both as
independent totals and double-count. Multi-day gaps cannot be allocated exactly
from two totals; retain estimated/missing coverage and provenance, not invented
exact daily use. Keep UTC RTC and one agreed business-timezone policy. TUF native
periods additionally depend on the meter's own clock; STIME currently sets the
controller RTC, not the TUF meter clock.

### N04 — persistence lifetime and power loss (P1)

Wi-Fi, Supmea and WDT records share flash-emulated EEPROM with the new valve.
The valve makes two sector commits per real state change. CRC/checksum and
readback are useful but do not make a shared-sector erase power-fail atomic.
Failure can affect several records. The daily Supmea checkpoint limits ordinary
flow wear; fault/reset/valve activity adds to the same sector's erase budget.

The F401 datasheet lists 10 kcycles flash endurance. An illustrative 10 valve
state changes/day produces 20 sector commits/day; with one flow commit/day,
10,000/21 is about 476 days. This is a simple wear-budget calculation, not a
device-lifetime prediction or guarantee; retries, power, temperature and all
other writes must be included. Default inhibited valves do not generate that
actuation wear. [STM32F401xB/xC datasheet, Table 47](https://www.st.com/resource/en/datasheet/stm32f401rc.pdf).

Use one versioned storage owner, wear accounting and recoverable records. Decide
between an F401-specific reserved-flash journal and the available external SPI
flash/added FRAM after hardware review. Do not simply reserve another sector:
F401 sectors are unequal and current firmware already extends beyond 64 KiB.
Uploader preservation, brownout behavior, maximum acceptable lost consumption
and valve-state uncertainty must be acceptance requirements.

### N05 — telemetry delivery is not confirmed end to end (P1)

The node considers a complete local MQTT write successful. It has no server
storage ACK. The LoRa fragment ACK confirms the RF link, not MQTT forwarding
or server storage. `GatewayApp.cpp` dequeues an uplink and only logs failed
publication; no durable forwarding outbox preserves it through an outage.
Scheduled sleep can therefore follow local/link success without server receipt.

Add boot/session ID + sequence, duplicate-safe durable server receipt, a
bounded node/gateway outbox and explicit server receipt ACK. Distinguish
SENT, BROKER_CONFIRMED where available, SERVER_STORED and NODE_EXECUTED.
Preserve command-first scheduling and expose queue saturation/drop counters.
Define a battery-safe retry/offline policy instead of remaining awake forever.
The current PubSubClient supports publish QoS 0 only: changing a QoS constant
does not add publish QoS 1. Upstream also now marks it unmaintained; any replacement
needs TinyGSM compatibility and timing tests, not an automatic upgrade.
[PubSubClient upstream](https://github.com/knolleary/pubsubclient/blob/master/README.md).

### N06 — sample age, diagnostics and commissioned limits (P1/P2)

Status timestamp is refreshed at publication, but its sensor values may be
from the prior poll. Command Telemetry intentionally returns cached readings.
Add independent sample timestamps/ages or monotonic age, group validity/reason,
last-good time, transport/error counters and a configurable stale-data policy.
Keep the user's zero/invalid behavior on failed polls; stale/unavailable is not
a genuine measured zero or zero water consumption.

Expose firmware/build/schema/config identity, reset reason/stage, uptime/boot
ID, modem-recovery counts, storage health, RTC trust/age, effective rates and
power state. The existing WDT counter alone cannot identify why a fleet node resets.
Persist approved SRATE/STRAN settings carefully: they currently change RAM and
can revert on reboot/RTC Standby. Do not add per-loop flash writes.

Require installation-specific maximum flow, sensor units/register maps, battery
calibration, voltage limits and RTC policy. Supmea's jump-rejection limit defaults
to zero (disabled until commissioned). Float cumulative meter readings lose
resolution at large totals: casting them into uint64 liters cannot restore
lost information. Verify whether the exact meter has a higher-precision totalizer.
Sondas Modbus support is still a compatibility profile; its available manual
describes SDI-12. Simulator success is not proof of the physical Sondas map.

### N07 — hardware-dependent safety and latency (deployment gate)

Supplier valve pulse timing and opening polarity remain unknown: retain zero
durations/false confirmation. TIM10 protects a foreground stall while interrupts
work, not every possible MCU failure; assess an independent pulse limiter.
Measure PC13 STBY bias during reset/Standby, driver current/transients and actual
valve movement. A latching valve is not automatically physically fail-closed.
LoRa AUX shares PC13, so valve operation is intentionally inhibited on those
profiles until a separate pin/wiring change is approved.

SIM DTR/RI/PWRKEY sleep/wake cannot be added by software alone on the current
routing. Keep unsupported combinations rejected. Verify the production PCB/MCU
variant: builds currently select BLACKPILL_F401CC although the project describes
STM32F401RCT6. Confirm pin/clock/bootloader/linker settings for the actual assembly.

Commands have cooperative priority, not hard real-time preemption through every
TinyGSM/flash operation. Measure command latency under four-sensor failures,
network loss, flash checkpoints and LoRa reassembly before setting an SLA.
Do not shorten or extend the 30-second watchdog based only on host tests.

## 6. Proposed release sequence

Each phase needs its own reviewable branch, regression evidence, final-folder
backup, focused changes and Git push. Preserve release ancestry and bench/private
configuration. No secret files, runtime DBs or configured firmware binaries in Git.

| Phase | Scope | Compatibility / approval gate |
| --- | --- | --- |
| 1 — server correctness and isolation | S01–S05, S08–S09; safe DOM rendering, tenant/role boundaries, strict topic/numeric/API validation, accurate SUBACK readiness. Add failing regression cases before fixes. | No protobuf change. Preflight tenant DB-name collisions; back up and approve migrations. Lowest firmware risk; recommended first. |
| 2 — trustworthy command lifecycle | IDs for every command; durable audit with actor/node/company/target/time/result, bounded ACK timers, supersession/order, rejection reason and duplicate handling; resolve S07. Coordinate publication callbacks without blocking RX. | Existing request/ACK fields can cover the first step. Any new result/reason/expiry fields are append-only and need joint schema release. No automatic stale valve retry. |
| 3 — calendar correctness and storage design | N03–N04: sticky per-period quality, finalized periods/coverage, recovery tests and approved wear/power-fail-safe storage. | Requires schema/storage migration design. External memory/pin changes are separate hardware decisions. Preserve originals and define allowable loss. |
| 4 — authenticated transport | N01–N02: versioned AEAD/freshness, per-node keys, authenticated identity, strict codec, broker ACL/TLS and secure deployment defaults. | Joint server/node/gateway migration; benchmark maximum frames, flash/RAM, nonce uniqueness and modem capability. Production actuator gate; not optional merely because scheduled after compatible fixes. |
| 5 — confirmed delivery and diagnostics | N05–N06: sequence/outbox/receipt ACK, gateway durability, retry/battery policy, per-sensor freshness, reset/storage/network diagnostics and persistent effective rates. | Append fields only; recompute nanopb/envelope/MQTT/LoRa capacities, update all descriptors and older-node handling. Depends on storage and authentication design. |
| 6 — deployment, CI and professional operations | App factory/modules, absolute configured data paths, controlled migrations, locked dependencies, service startup/health, rotating structured logs, consistent SQLite concurrency/retention/backups, CI and staged load/soak tests. | Start with a single supervised ingestion owner; select a WebSocket-compatible production server for the target OS. Scale workers only with an approved shared-state design. |

For deployment, Socket.IO's documented production/websocket/shared-worker
requirements must be respected; simply adding multiple Flask workers would
duplicate the current global broker state and break room coordination.
[Flask-SocketIO deployment](https://flask-socketio.readthedocs.io/en/latest/deployment.html).

## 7. Optional professional additions after correctness/security

- Server device registry: expected sensors, addresses, model/map revision,
  firmware/config identity, accepted power policy and commissioning record.
- Separate node connectivity, sensor validity and storage-delivery health.
  Show scheduled sleeping, overdue, offline and unknown separately. Expected
  wake/report deadline plus measured grace prevents false sleeping-node alarms.
- Persistent server-side alarms for WDT growth, RTC uncertainty, storage faults,
  battery/flow limits and sensor loss; acknowledge/escalate with an audit trail.
  Thresholds require installation values. Browser-only notifications do not
  operate when nobody has the page open.
- Consumption views for either meter: finalized/provisional totals, coverage,
  source, quality and unit; export both primary and secondary flow meters.
- Command timeline: Pending / Submitted / Broker confirmed / Applied /
  Rejected / Expired / Unknown outcome. Never label missing ACK as not executed.
- Release manifest/build hash, pinned toolchain/dependencies and a one-command
  clean-clone build/test/package recipe. Extend the matrix to normal Wi-Fi,
  sensor subsets and deliberate invalid/conflicting configuration cases.
- Automated backup **restore** drill, DB size/retention policy and replay-safe
  recovery; stable paths avoid accidentally creating fresh DBs from another cwd.

Not first priorities: cosmetic UI redesign, RTOS rewrite, mass OTA flashing,
rewriting working sensor drivers or immediately replacing SQLite. OTA only
after a separately approved signed-image, bootloader and rollback design.
Choose database scaling from measured fleet load, not fashion.

## 8. Step-by-step verification for the proposed work

| Step | Test separately | Acceptance |
| --- | --- | --- |
| 1 | Reproduce S01–S09 with temp DBs/mock MQTT; add actual source regression cases. | Each new test fails on the baseline for its intended reason and passes after its focused fix. Existing suites still pass. |
| 2 | Anonymous/user/admin/supervisor access; company A/B sockets, company switching, log exports, broker lifecycle and colliding display names. | Correct allowed access; no cross-tenant leak/reconfiguration; no data overwritten by migration. |
| 3 | Harmless markup, malformed JSON, bad topic suffix/root/segments, NaN/Inf/oversized values and payloads. | Escaped text or controlled rejection; no command effect, parser crash or healthy-client disconnect. |
| 4 | Commands one at a time: GOSTM, SRATE, STRAN, STIME, WAKE and disconnected-coil VALVE. | Correct node/company, unique ID, explicit success/rejection, effective-setting readback; no publish-equals-execution claim. |
| 5 | Duplicate/delayed/reordered/lost commands and ACKs; rate retries plus newer valve command; server/node reboot mid-transaction. | No stale setting override/repeated valve action; controlled expiry; unknown outcome shown honestly; duplicate ACK does not reapply effects. |
| 6 | TUF/Supmea separately, HNDA/Sondas separately, all four, unplug/reconnect each, simulator negative frames. | Correct units/address/endian decoding; failed group zero/invalid, other sensors work; no cached-reading freshness claim. Real Sondas acceptance needs its actual interface/map. |
| 7 | Supmea midnight/month/year/leap day/DST, backward/forward RTC sync, meter reset, large cumulative values, missed days and sleep across boundaries. | Closed and open bucket reconciliation; estimates stay estimated; no fabricated exact gap allocation; no double-count or negative consumption. |
| 8 | Power cut/reset during every durable-write phase; unrelated Wi-Fi/WDT/flow/valve records; upload preservation and simulated wear exhaustion. | Defined recoverable state or Unknown; no stale valve position guarantee; bounded data loss; legacy migration preserved. Physical power-cut tests use an isolated safe rig. |
| 9 | SIM and Wi-Fi healthy/slow/offline/broker denied; 10 + 10 recovery and stuck function; rejected SUBACK. | Correct modem/controller reset stages and WDT count; no endless successful-looking subscription state; command latency measured. |
| 10 | LoRa node/gateway concurrent traffic, duplicates/missing fragments, full queues and broker outage. | RF ACK remains fast; outbox/receipt tracking prevents silent confirmed-loss; saturation/drops visible; command priority maintained. |
| 11 | Each supported power profile; failed upload, pending command, RTC untrusted, sleeping gateway constraints. | Existing policies preserved; receipt/retry/sleep policy explicit; no immediate deep-sleep wake promise; measured current/wake latency. |
| 12 | Valve scope test without coil, then supplier-approved safe rig; reset/Standby and interrupted pulse. | Verified polarity/timing/idle OFF/pull-down; actual movement checked independently; no unsafe auto-open; LoRa conflict still guarded. |
| 13 | Security vectors: bad tag/wrong key/topic binding, replay before/after reboot, expired request, invalid TLS certificate and unauthorized broker ACL. | Rejection before actuation; unique nonce enforcement; healthy traffic recovers; no downgrade of production security. |
| 14 | Agreed fleet load, slow SQLite/disk full/server restart, retention/export/backup restore, 24–72 h soak. | No unbounded memory/queue/log growth; no unexplained loss; alarm/delivery/latency targets met. Fleet scale and numeric limits agreed before the run. |
| 15 | Clean-clone CI, full ARM matrix, schema generation/compatibility, packet/flash/SRAM bounds and Doxygen. | Reproducible release; secret scan clean; no regression; final folder and Git commit manifest agree. |

Hardware tests, load targets, acceptable command latency, permitted consumption
loss and reliability targets must be agreed, not invented in this review.

## 9. Choices required before implementation

1. Deployment target: single-operator bench or multi-company field service;
   local Windows or another production host; expected node count/report rate.
2. Broker owner/service, access policy, certificates and the exact SIM800/ESP
   AT firmware capabilities. Secrets must be configured privately, not in chat.
3. Command semantics: who may actuate, allowed broadcast policy, critical close
   priority, queue supersession, lost-ACK response and operator confirmation.
4. Calendar authority and reporting accuracy: finalized vs provisional volumes,
   forward vs net consumption, business timezone and permitted estimation/data loss.
5. Persistence hardware/layout/endurance target and upload/power-loss policy.
6. Actual Sondas specification, MCU/board variant and valve supplier timing/polarity;
   approved hardware changes for LoRa/valve and SIM sleep if required.

Recommended approval scope now: **Phase 1 compatible server fixes**, plus a
reviewed Phase 2 command-order/correlation design. Define Phases 3–5 before
changing schemas/security/storage. Keep the delivered valve inhibit in place.

This report proposes work; it does not claim these corrections already exist.
