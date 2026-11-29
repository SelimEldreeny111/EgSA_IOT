# FreeRTOS Porting Study — WIOT Arduino Firmware (STM32F401)

| | |
|---|---|
| Document | Technical feasibility study (no implementation) |
| Firmware | `Node/IoT_Node_Encrypted` (Arduino, STM32duino core 2.12.0) |
| Target | STM32F401 (Cortex-M4F, 84 MHz, 256 KB flash, 64 KB RAM) |
| Roles covered | LoRa sensor node, LoRa → Wi-Fi/MQTT gateway, direct-MQTT sensor node |
| Kernel evaluated | FreeRTOS V10.3.1, `GCC/ARM_CM4F` port (from STM32CubeF4 1.28.3) |
| Date | 26 November 2026 |
| Status | Study only. No firmware file was changed. |

---

## 1. Executive summary

**Question.** Should the Arduino firmware move from its cooperative super-loop to FreeRTOS? What would it cost in memory? What are the benefits and risks for this specific architecture?

**Answer in one paragraph.** FreeRTOS fits in memory on all three roles. The kernel costs about **6–7 KB of flash** and **at most 0.6 KB of fixed RAM**, both measured. Most of the added RAM goes to task stacks: **about 14 KB on the gateway and 16–17 KB on the nodes**, sized from measured worst-case call chains. Free RAM after the port would be **20 KB on the gateway, 14 KB on the LoRa node and 21 KB on the direct-MQTT node**. Removing MQTT objects that LoRa-node builds link but never use recovers another 6.5 KB there. The clearest technical gain is on the **gateway**. Today a blocking MQTT/Wi-Fi call (up to 8 s) stops LoRa reception. That is why the node waits 12 s for each LoRa ACK and why MQTT work is deferred during LoRa transfers. Separate tasks remove that coupling. On the **sensor nodes** the gain is smaller and the risk is higher, because the low-power modes (Stop, Standby, LoRa wake-on-radio) and the watchdog design all assume one thread owns the CPU.

**Recommendation.** Port in phases, **gateway first**, and treat the nodes as a separate decision:

1. **Phase 0 (no RTOS yet).** Prepare the code: a delay abstraction, a logging lock, peripheral ownership, and removal of the dead MQTT objects in LoRa-node builds.
2. **Phase 1.** Gateway on FreeRTOS (always NORMAL power, so no low-power redesign).
3. **Phase 2.** LoRa node, NORMAL profile only.
4. **Phase 3.** Node low-power profiles. This is the highest risk and should start only if Phase 2 shows a real benefit.

Keep the existing modules as the logic and make tasks thin wrappers around them. That keeps the 400-check host parity suite and the STM32CubeIDE port meaningful.

---

## 2. Scope and method

All numbers in this study were **measured on this code base** unless marked *estimate*.

| Item | How it was obtained |
|---|---|
| Flash / static RAM per role | `arduino-cli compile`, FQBN `STMicroelectronics:stm32:GenF4:pnum=BLACKPILL_F401CC` (STM32F401, 256 KB / 64 KB, same memory as the STM32F401RC board), GCC 14.2.1 `-Os`, `*.example` configuration, all four RS485 sensors enabled, NORMAL power profile |
| Largest RAM objects | `arm-none-eabi-nm --size-sort` on the linked ELF |
| Worst-case stack per code path | Rebuilt with `-fstack-usage -fcallgraph-info=su`. A call-graph walk over all 253 compilation units (sketch, libraries, core, HAL) found the deepest path from each entry point. The two function-pointer calls that matter were added by hand: the Modbus-wait command hook and the PubSubClient message callback. |
| FreeRTOS kernel cost | FreeRTOS 10.3.1 compiled and linked for Cortex-M4F with the same GCC, `-Os`, `--gc-sections`, `heap_4`, against a no-kernel baseline. Three variants: minimal, with software timers, with newlib re-entrancy. |
| Interrupt priorities, `delay()`, SysTick | Read from the installed STM32duino core 2.12.0 (`SrcWrapper/inc/*.h`, `wiring_time.c`, `clock.c`) |

**Limits of the stack figures.** Static analysis cannot see inside precompiled newlib (`vsnprintf`, `malloc`, `memcpy`), and a few virtual `Print`/`Stream` calls stay unresolved. Every budget below therefore adds **25 % plus 512 B** to the measured figure. The 512 B covers newlib formatting and the Cortex-M4F floating-point context that is saved on a task's stack. Final sizes must be confirmed on the board with `uxTaskGetStackHighWaterMark()`.

---

## 3. Current architecture (baseline)

### 3.1 Execution model

The firmware is a **single-threaded cooperative super-loop** (`IoT_Node_Encrypted.ino`):

- `setup()` arms the IWDG, initialises the role (`gatewaySetup()` or `setup_Init()`), the journal and the power manager.
- **Sensor node** `loop()`, in priority order:
  1. Poll LoRa or MQTT commands.
  2. Advance the asynchronous MQTT publish (direct-MQTT builds).
  3. Step the SPI-flash journal.
  4. Read **one** RS485 sensor per pass (`SensorPollCycle`).
  5. Send Status when the transmit period has passed.
  6. Run the power policy.
- **Gateway** `gatewayLoop()`: service LoRa input. If no LoRa transfer is active, keep MQTT alive (`ensureMqttConnection()`, `mqttLoop()`). Then forward every completed LoRa frame to MQTT.

Concurrency is already emulated by hand in three places:

| Mechanism | Where | Purpose |
|---|---|---|
| Command service inside Modbus waits | `setRs485CommandService(serviceNodeCommandsDuringSensorWait)` | Handle LoRa/MQTT commands while a Modbus reply (up to 2 s) is awaited |
| LoRa transfer priority | `isLoraReceiveTransactionActive()` in `GatewayApp.cpp` | Defer MQTT work while a node's fragments are arriving |
| Long LoRa ACK timeout | `kLoraFragmentAckTimeoutMs = 12000` (AppConfig.h:900) | Comment: *"ESP-AT/MQTT calls can occupy the gateway for up to the configured eight-second socket timeout"* |

### 3.2 Blocking points

| Operation | Typical / maximum blocking | File |
|---|---|---|
| Modbus request/response (per register block) | up to 2 s response timeout, 100 ms between requests | `TufSensor.cpp`, `SupmeaSensor.cpp`, `ModbusMaster` |
| LoRa transmit + fragment ACK wait | 0.8 s per frame; up to 12 s × 3 attempts | `LoraLink.cpp` |
| LoRa post-frame guards | 200–500 ms busy `delay()` | `LoraLink.cpp` (15 `delay()` calls) |
| MQTT socket operations (TinyGSM / PubSubClient) | up to 8 s socket timeout | `MQTT.cpp` |
| Wi-Fi join / SIM800 GPRS attach | seconds to tens of seconds | `MQTT.cpp`, `IoT_Node.cpp` |
| EEPROM emulation commit (`eeprom_buffer_flush()`) | erases flash **sector 5 (128 KB)**; the CPU cannot fetch code from flash during the erase (around 1–2 s on the F401; check the datasheet) | Reset counters, Supmea checkpoint, valve state, Wi-Fi credentials |

`delay()` in the STM32duino core is a **busy-wait** that only calls the weak `yield()` (`wiring_time.c:37`). There are about 38 `delay()` calls in project code, plus the internal polling loops of TinyGSM and ModbusMaster.

### 3.3 Watchdog and power design

- One IWDG (30 s) is refreshed at named checkpoints (`serviceHardwareWatchdog(WatchdogStage::…)`). The stage is stored in a `.noinit` record (`Watchdog.cpp:29`), so the next boot reports where the firmware hung.
- `PowerManager.cpp` (1,398 lines) owns the CPU for NORMAL, REMOTE_WAKE (CPU Sleep/WFI), RTC_PERIODIC and QUEUED (Standby), and LORA_WOR (Stop with EXTI/RTC wake, clock restore after Stop).

---

## 4. Memory baseline (measured)

### 4.1 Flash and static RAM

| Role (all four sensors, NORMAL) | Flash used | Static RAM (.data + .bss + .noinit) | RAM left for stack + heap |
|---|---|---|---|
| LoRa sensor node | 105,420 B (40 %) | 34,644 B (53 %) | 30,892 B |
| LoRa → Wi-Fi gateway | 60,812 B (23 %) | 30,432 B (46 %) | 35,104 B |
| Direct-MQTT sensor node (ESP8266) | 104,704 B (40 %) | 25,980 B (40 %) | 39,556 B |

The run-time heap use is small: the PubSubClient packet buffer (`setBufferSize(1024)`, MQTT builds only) plus newlib internals.

### 4.2 Largest RAM objects (LoRa node)

| Object | Bytes | Note |
|---|---|---|
| `eeprom_buffer` (EEPROM emulation) | 8,192 | STM32duino EEPROM library |
| `g_reassembly` (LoRa reassembly contexts) | 5,312 | 8 contexts |
| 4 × `HardwareSerial` (SerialMon, Serial1, SerialAT, SerialLoRa) | 4,704 | 512 B RX + 512 B TX ring each (`build_opt.h`) |
| `g_publishQueue` (MQTT publish queue) | 3,228 | **Unused in a LoRa node** but linked |
| Journal (`TelemetryArchive`) | 2,628 | SPI-flash journal state |
| `g_pendingFrames` (LoRa completed frames) | 2,592 | 4 frames |
| `gsmClient` + `bufferedClient` (TinyGSM) | 2,116 | **Unused in a LoRa node** but linked |
| LoRa RX buffer | 652 | |

**Observation (independent of FreeRTOS).** A LoRa node links about **6.5 KB of RAM it never uses**: the MQTT publish queue, two TinyGSM clients and the placeholder `SerialAT`. Removing them from LoRa-only builds is a cheap gain either way.

### 4.3 Worst-case stack per code path (measured, before margin)

| Code path | LoRa node | Gateway | MQTT node |
|---|---|---|---|
| Whole `loop()` today (the single stack the super-loop needs) | **5,476 B** | **3,020 B** | **4,892 B** |
| LoRa command handling (`pollLoraCommands`) | 4,244 B | — | — |
| MQTT command handling (`serviceMqttPriorityCommands`, incl. callback) | — | 1,892 B (`mqttLoop`) | 3,660 B |
| Build encrypted Status (`buildEncryptedStatusPayload` / `triggerAsyncPublish`) | 2,732 B | — | 3,404 B |
| LoRa transmit (`sendLoraFrame`) | 2,212 B | — | — |
| LoRa receive (`serviceLoraInput`) | 1,812 B | 2,180 B | — |
| MQTT connect / publish | — | 1,020 / 1,044 B | 1,020 B |
| Journal step / capture | 1,348 / 1,316 B | — | — |
| Sensor reads **without** the nested command hook (TUF / Supmea / HNDA / Sondas) | 508 / 812 / 320 / 320 B | — | 812 B (Supmea) |
| Interrupt handlers (USART, SysTick, RTC alarm, EXTI, TIM) | ≤ 48 B each | same | same |

The deepest path on the node shows the cost of the hand-made concurrency: **Supmea Modbus read → Modbus wait hook → LoRa command → GET_TELEMETRY reply encoding → debug print**. The biggest single frames are `encodeEncryptedMessage` (2,040 B), `processIncomingWireFrames` (1,416 B), `pollLoraCommands` (1,368 B) and `decodeEncryptedCommandPayload` (1,352 B). Most of that is 640-byte codec buffers held on the stack.

---

## 5. Cost of FreeRTOS itself (measured)

### 5.1 Kernel

FreeRTOS 10.3.1, `ARM_CM4F` port, `heap_4`. Configuration: preemption, 7 priorities, 1 kHz tick, mutexes, counting semaphores, task notifications, static and dynamic allocation, stack-overflow check method 2, malloc-failed hook. Measured as the difference from a no-kernel baseline:

| Variant | Flash | Fixed RAM (kernel state, excluding stacks/heap) |
|---|---|---|
| Minimal (no software timers) | 5,944 B | ≈ 0.3 KB |
| With software timers (timer task + queue) | 7,168 B | ≈ 0.55 KB (+ timer task stack) |
| + newlib re-entrancy (`configUSE_NEWLIB_REENTRANT`) | +96 B | ≈ +180 B per task |

| Per-object cost | RAM |
|---|---|
| Task control block (TCB) | 80 B |
| Idle task stack (minimum) | 512 B |
| Timer service task stack (if timers are used) | 1,024 B (configurable) |
| Queue | ≈ 80 B + item storage |
| Mutex / semaphore | ≈ 80 B |
| Dynamic allocation overhead (`heap_4`) | 8 B per block |
| Interrupt stack (MSP after the scheduler starts) | keep ≥ 1 KB |

**Integration glue.** The STM32duino FreeRTOS library adds tick, heap and `yield()` integration code, and optionally the CMSIS-RTOS2 wrapper. That was *not* measured, because the library is not installed on this PC. *Estimate:* 1–4 KB of flash. Total flash cost therefore ≈ **8–12 KB**, which takes the node from 40 % to about 45 % of 256 KB.

**CPU cost.** A 1 kHz tick and context switches of a few hundred cycles each use well under 1 % of an 84 MHz Cortex-M4.

### 5.2 Integration facts for the Arduino core (verified in core 2.12.0)

- `SysTick_Handler` calls `HAL_IncTick()` and then the weak `osSystickHandler()` (`SrcWrapper/src/stm32/clock.c:65`). That is the hook an RTOS library uses, so the HAL millisecond tick and the RTOS tick share SysTick.
- `delay()` busy-waits and calls the weak `yield()`. Under FreeRTOS a busy `delay()` **keeps the CPU from lower-priority tasks**. Each one must become `vTaskDelay()`.
- Default interrupt priorities: **UART = 1**, EXTI = 6, TIM = 14 (`uart.h:54`, `interrupt.h:56`, `timer.h:32`). FreeRTOS on Cortex-M allows `…FromISR()` calls only from interrupts at or below `configMAX_SYSCALL_INTERRUPT_PRIORITY` (typically 5). EXTI and TIM callbacks may therefore notify tasks; **UART interrupts may not** unless `UART_IRQ_PRIO` is lowered. Tasks will have to poll the UART rings, which is safe: a 512-byte ring lasts 44 ms at 115,200 baud and 530 ms at 9,600 baud.
- The core provides no "byte received" callback from `HardwareSerial`. Event-driven UART tasks would need either polling (5–20 ms) or a small core change.

---

## 6. Proposed task architecture

**Principle: thin tasks.** Existing modules keep their logic (`LoraLink`, `CommandHandler`, `TelemetryArchive`, sensor drivers, `PowerManager` decisions). Tasks add only scheduling, ownership and queues. Each peripheral and each non-thread-safe library has exactly one owner task.

### 6.1 Gateway (recommended first target)

```
            ┌──────────────┐  completed frame (handle)   ┌──────────────┐
 E32 UART ─►│  LoRa task   │ ──────── queue ───────────► │  MQTT task   │──► ESP8266 UART ──► broker
 (USART1)   │  prio 4      │ ◄─────── queue ──────────── │  prio 3      │
            │ RX, ACK, TX  │   validated command (copy)  │ TinyGSM,     │
            └──────┬───────┘                             │ PubSubClient │
                   │ heartbeat                           └──────┬───────┘
                   ▼                                            │ heartbeat
            ┌──────────────┐ ◄──────────────────────────────────┘
            │ Supervisor   │  prio 5, every 1 s: refresh IWDG only if every
            │ (watchdog)   │  task reported within its own deadline
            └──────────────┘
```

| Task | Owns | Priority | Stack (measured → budget) |
|---|---|---|---|
| LoRa | E32 UART, M0/M1/AUX, reassembly, fragment ACKs | 4 (high) | 3,020 → **4,352 B** |
| MQTT | ESP8266 UART, TinyGSM, PubSubClient, Wi-Fi recovery | 3 | 1,892 → **3,072 B** |
| Supervisor | IWDG, per-task heartbeats, diagnostics | 5 (highest, short) | **1,024 B** (estimate) |
| Idle | WFI in idle hook | 0 | 512 B |

### 6.2 LoRa sensor node

| Task | Owns | Priority | Stack (measured → budget) |
|---|---|---|---|
| Radio | E32 UART, LoRa TX queue, RX reassembly | 4 | 2,212 → **3,328 B** |
| Application | Command decode/execute/reply, Status build, journal | 3 | 4,244 → **5,888 B** |
| Sensor | RS485 / Modbus, battery ADC, sample cycle | 2 | 1,316 (incl. journal capture) → **2,304 B** |
| Supervisor | IWDG, heartbeats, power-policy decisions | 5 | **1,536 B** (estimate; LORA_WOR paths not measured) |
| Idle | WFI / tickless idle | 0 | 512 B |

The Modbus-wait command hook (`setRs485CommandService`) is no longer needed. The Application task runs while the Sensor task is blocked on a Modbus reply. That alone shrinks the sensor path from 5,476 B to 812 B.

### 6.3 Direct-MQTT sensor node

| Task | Priority | Stack (measured → budget) |
|---|---|---|
| MQTT (connection, PubSubClient loop, command callback, publish) | 4 | 3,660 → **5,120 B** |
| Application (Status build, journal) | 3 | 3,404 → **4,864 B** |
| Sensor | 2 | 812 → **2,304 B** |
| Supervisor | 5 | **1,536 B** (estimate) |
| Idle | 0 | 512 B |

---

## 7. Memory budget (static allocation, all values in bytes)

| | Gateway | LoRa node | MQTT node |
|---|---|---|---|
| Static RAM today | 30,432 | 34,644 | 25,980 |
| Task stacks (section 6) | 8,960 | 13,568 | 14,336 |
| Kernel fixed state | 550 | 550 | 550 |
| TCBs (5 tasks × 80) | 400 | 400 | 400 |
| newlib re-entrancy (5 × 180) | 900 | 900 | 900 |
| Queues / IPC buffers | 1,420 | 200 | 200 |
| Interrupt stack (MSP) | 1,024 | 1,024 | 1,024 |
| Heap (PubSubClient buffer) | 1,100 | — | 1,100 |
| **Total RAM** | **44,786** | **51,286** | **44,490** |
| **Free of 65,536** | **20,750 (32 %)** | **14,250 (22 %)** | **21,046 (32 %)** |
| Free after removing unused MQTT objects from the LoRa node (§4.2) | — | 20,770 (32 %) | — |

| Flash | Gateway | LoRa node | MQTT node |
|---|---|---|---|
| Today | 60,812 | 105,420 | 104,704 |
| With FreeRTOS (+8 … 12 KB, §5.1) | ≈ 70 KB (27 %) | ≈ 116 KB (45 %) | ≈ 115 KB (45 %) |

**Comparison with today.** The super-loop needs one stack for its deepest path (3–5.5 KB). With FreeRTOS every task needs its own worst case, so stack RAM grows **2.5 to 3 times** (to 9–14 KB). RAM remains the binding resource on the LoRa node. All task stacks and queues should be allocated **statically** (`xTaskCreateStatic`, `xQueueCreateStatic`) so the linker checks the RAM budget and nothing can fail at run time.

---

## 8. Advantages for this architecture

| # | Advantage | Concrete effect here |
|---|---|---|
| A1 | **LoRa no longer waits for MQTT (gateway)** | A Wi-Fi join or an 8 s MQTT socket timeout no longer blocks LoRa reception and ACKs. The 12 s fragment-ACK timeout, sized around that blocking, could drop to about 2–3 s. That matters more now that a lost 300-byte frame costs one full ACK timeout. |
| A2 | **MQTT keepalive no longer deferred** | Today MQTT work stops during a node's LoRa transfer (up to `kLoraTransactionPriorityMs` = 15 s against a 45 s keepalive). With separate tasks both proceed. |
| A3 | **Commands during sensor reads without nesting (nodes)** | Removes the Modbus-wait hook and its 5.5 KB nested call chain. Command latency no longer depends on which sensor is being read. |
| A4 | **Per-task watchdog diagnosis** | The supervisor knows which task missed its deadline. Today the boot report names only the last stage the single loop reached. |
| A5 | **Lower gateway current in NORMAL mode** | Today the gateway loop polls continuously at 100 % CPU. With blocked tasks the idle task can sleep the core (WFI) between polls. |
| A6 | **Simpler scheduling code** | `vTaskDelayUntil()` replaces the hand-made `SensorPollCycle` / `lastReadMs` / `lastSendMs` / priority-flag logic. |
| A7 | **Room to grow** | Future features (OTA download, second radio, local display, more nodes per gateway) become new tasks instead of new interleavings in one loop. |
| A8 | **Industry-standard kernel** | Well documented, MIT licensed, supported by STM32CubeMX (CMSIS-RTOS2), trace tools (SEGGER SystemView, Percepio Tracealyzer) and thread-aware debugging in STM32CubeIDE. |

---

## 9. Disadvantages and risks

| # | Risk / cost | Impact | Likelihood | Mitigation |
|---|---|---|---|---|
| R1 | **RAM**: +14–17 KB; the LoRa node keeps only 14 KB free (22 %) | High | Certain | Static allocation; remove unused MQTT objects (+6.5 KB); merge tasks; tune stacks from on-board high-water marks |
| R2 | **Loss of validated behaviour**: the firmware is the tested reference (watchdog stages, ACK timing, power cycles, 400 host checks). Threading changes timing everywhere. | High | High | Thin-task design keeps logic modules unchanged; phase the port; rerun the parity suite and the bench checklist each phase |
| R3 | **Libraries that are not thread-safe**: TinyGSM, PubSubClient, ModbusMaster, `HardwareSerial` writers, STM32duino EEPROM buffer, STM32RTC, SPI | High | Certain | One owner task per library/peripheral; other tasks talk to it through queues |
| R4 | **Shared state races** (`AppState`, command replay cache, journal, valve state, counters) | High | High | Move state into its owner task or protect it with a mutex; no shared globals without an owner |
| R5 | **Busy-waiting code** (`delay()` ≈ 38 calls, TinyGSM/ModbusMaster polling) starves lower priorities | Medium | Certain | Replace `delay()` with `vTaskDelay()`; run polling libraries in low-priority tasks; set `yield()` to `taskYIELD()` |
| R6 | **Low-power modes** (Stop/LORA_WOR): SysTick stops in Stop, so the RTOS tick must be corrected; the clock tree must be restored before tasks resume; wake sources must notify tasks | High | Certain (node) | Enter Stop only from the supervisor with the scheduler suspended; correct the tick with `vTaskStepTick()` from the RTC; or use tickless idle driven by the RTC wake-up timer. Standby is unaffected (it resets the MCU). |
| R7 | **Watchdog redesign**: IWDG refresh moves from stage checkpoints to a supervisor checking per-task heartbeats with per-task deadlines (Wi-Fi join, 12 s ACK wait, Modbus 2 s) | Medium | Certain | Keep `WatchdogStage` semantics per task in the `.noinit` record; keep `forceHardwareWatchdogReset()` |
| R8 | **Debug output interleaving**: several tasks printing to `SerialMon` | Low | Certain | One mutex per log line (the logger already formats into a 256 B stack buffer, so it is re-entrant up to the UART write) |
| R9 | **Interrupt priority rules**: UART interrupts at priority 1 cannot call FreeRTOS APIs | Medium | Certain | Poll the UART rings from tasks, or lower `UART_IRQ_PRIO` to ≥ 5 and re-test for overruns at 115,200 baud |
| R10 | **Stack overflow / priority inversion / deadlock**: new failure classes | Medium | Medium | `configCHECK_FOR_STACK_OVERFLOW 2`, mutexes with priority inheritance, a fixed lock order, `configASSERT`, trace tooling |
| R11 | **Parity with the STM32CubeIDE port** is lost unless both are ported | Medium | Certain | Decide which firmware is the reference (section 11) |
| R12 | **Debugging is harder in the Arduino IDE** (no thread-aware debugger) | Medium | Certain | Use STM32CubeIDE or VS Code + OpenOCD for debugging, or trace output |

### What FreeRTOS does **not** fix

- **Flash erase stalls.** `eeprom_buffer_flush()` erases a 128 KB sector, and the F401 cannot fetch code from flash during the erase. No task and no interrupt handler runs; a UART byte arriving then is lost. This is the same today; only RAM-resident handlers plus DMA would change it.
- Radio air time, modem latency and server round trips stay the same; FreeRTOS only lets other work proceed meanwhile.
- The E32 transparent-mode limits from the 300-byte frame change still apply.

---

## 10. Technical design notes

1. **Kernel source.** Use the STM32duino `STM32FreeRTOS` library for the Arduino build. It hooks `osSystickHandler()` and supplies heap/newlib integration. Its version and default heap scheme must be checked when it is installed; it is **not installed on this PC**. Recommended settings: `configSUPPORT_STATIC_ALLOCATION 1`, `configUSE_NEWLIB_REENTRANT 1` (or a strict no-`printf`-outside-logger rule), `configCHECK_FOR_STACK_OVERFLOW 2`, `configUSE_MALLOC_FAILED_HOOK 1`, `configMAX_SYSCALL_INTERRUPT_PRIORITY 5`.
2. **`setup()` / `loop()`.** Create all tasks in `setup()` and call `vTaskStartScheduler()`; `loop()` is then never executed. Hardware early-boot steps (valve safety pins, reset-cause capture, Standby hand-off) stay before the scheduler starts.
3. **IPC.** Pass frame *handles* (indices into the existing `g_pendingFrames` / reassembly buffers), not 640-byte copies, wherever ownership can be transferred. Use task notifications for simple "work available" signals.
4. **Watchdog.** Each task registers a heartbeat and a maximum silent time. The supervisor refreshes the IWDG only if every live task is inside its deadline, and records the overdue task and its stage in `.noinit`.
5. **Power.**
   - NORMAL and REMOTE_WAKE: an idle hook with `__WFI()` (or tickless idle).
   - RTC_PERIODIC and QUEUED: the supervisor enters Standby once every task reports "quiescent".
   - LORA_WOR: the supervisor suspends the scheduler, enters Stop, restores HSE/PLL, corrects the tick, then resumes. EXTI wake (PA12/PC13) notifies the Radio task.
6. **Timeouts.** After the gateway port, re-derive `kLoraFragmentAckTimeoutMs` (12 s), `kLoraTransactionPriorityMs` (15 s) and the guard delays from measured LoRa-task latency instead of MQTT blocking time.

---

## 11. Alternatives

| Option | RAM impact | Effort | Risk | Solves gateway coupling (A1/A2) | Solves node nesting (A3) |
|---|---|---|---|---|---|
| **O1 Keep super-loop, make MQTT/Wi-Fi non-blocking** (asynchronous state machines around ESP-AT) | ≈ 0 | Medium | Medium (TinyGSM is synchronous; would need replacing, as the CubeIDE port already did with its own AT/MQTT client) | Yes | Partly |
| **O2 FreeRTOS on the gateway only** | +14 KB (20 KB free) | Medium | Low–medium (gateway is always NORMAL power) | **Yes** | n/a |
| **O3 FreeRTOS on all roles** | +14–17 KB | High | High (low-power modes, watchdog, re-validation) | Yes | Yes |
| **O4 FreeRTOS on the STM32CubeIDE port** (CubeMX CMSIS-RTOS2) | similar | High | Medium | Yes | Yes |

O4 note: CubeMX generates the FreeRTOS integration, uses a separate timer for the HAL timebase, and CubeIDE has thread-aware debugging. The CubeIDE port's program area is limited to 128 KB (node 66 KB today, so ≈ 76 KB with the kernel, which still fits). If the CubeIDE port is to become the long-term firmware, an RTOS design done there avoids porting twice.

---

## 12. Recommended plan

| Phase | Content | Exit criteria | Effort (*rough estimate*) |
|---|---|---|---|
| **0 — Preparation (no RTOS)** | Delay abstraction (`appDelayMs()` mapped to `delay()` for now); single logging entry point with a lock hook; written ownership map of peripherals and globals; drop unused MQTT objects from LoRa builds (+6.5 KB RAM) | Host parity suite 400/400; bench unchanged | ≈ 1 week |
| **1 — Gateway on FreeRTOS** | LoRa, MQTT and supervisor tasks; queues; per-task IWDG supervision; static allocation | 24 h two-node bench (checklist Q7); LoRa ACKs keep flowing during forced Wi-Fi loss and MQTT reconnects; stack high-water marks ≥ 25 % free; no IWDG resets | 2–3 weeks |
| **2 — LoRa node, NORMAL profile** | Radio, Application, Sensor and supervisor tasks; Modbus hook removed | All commands 1–14 with correct replies during sensor reads; journal and history download; 24 h soak | 3–4 weeks |
| **3 — Node low-power profiles** | REMOTE_WAKE (idle WFI), RTC_PERIODIC/QUEUED (Standby), LORA_WOR (Stop + tick correction + clock restore) | Current draw equal to today's measurements (checklist P1–P7); 20 wake cycles each without IWDG resets | 3–5 weeks |

**Go / no-go for Phase 2 and 3.** Continue to the nodes only if a concrete need appears: more sensors per node, faster command response during long Modbus reads, or a new concurrent feature. For the current two-node, one-gateway system the node super-loop works; the gateway is where FreeRTOS pays back first.

---

## 13. Verification strategy

- **Host.** Keep the logic modules free of RTOS calls so the existing 400 host checks keep running unchanged. Add a host build of the task layer on the FreeRTOS **Windows (MinGW) or POSIX port** to co-simulate gateway tasks with the existing LoRa and ESP-AT emulators.
- **Target.**
  - Stack high-water marks for every task (`uxTaskGetStackHighWaterMark`), logged by the supervisor.
  - Stack-overflow and malloc-failed hooks that record a reason in `.noinit` before resetting.
  - Run-time statistics (`configGENERATE_RUN_TIME_STATS`) during the soak, to confirm CPU idle time.
  - The existing `BENCH_TEST_CHECKLIST.md` sections repeated per phase.
- **Fault injection.** Hang each task in turn (watchdog self-test per task); unplug the access point; flood LoRa from two nodes at once.

---

## 14. Open items to verify before implementation

1. Version and default heap scheme of the STM32duino `STM32FreeRTOS` library (not installed here), and how it overrides `yield()` / `delay()`.
2. Exact flash-sector erase time from the STM32F401 datasheet, and whether any UART overrun during an EEPROM commit is visible today.
3. Stack of the LORA_WOR / Standby power paths. The figures here are for the NORMAL profile; repeat the call-graph measurement with those profiles enabled.
4. Whether the TinyGSM ESP8266 driver can run in a low-priority task without missing `+IPD` data when the LoRa task preempts it. This depends on the 512-byte UART ring plus TinyGSM's 1 KB RX buffer; test at the highest MQTT downlink rate.

---

### Appendix A — Measured stack paths (deepest chains)

- **LoRa node `loop()` (5,476 B):** `loop → sampleSupmeaFlowMeter → readSupmeaSensor → readHoldingRegister → ModbusMaster::ModbusMasterTransaction → serviceNodeCommandsDuringSensorWait → pollLoraCommands → handleGetTelemetryCommand → encodeEncryptedMessage → WiotDebug::print → Print::write`
- **Gateway `loop()` (3,020 B):** `loop → gatewayLoop → receiveLoraFrame → processIncomingWireFrames → transmitWireFrame (ACK) → WiotDebug::print → Print::write`
- **MQTT node `loop()` (4,892 B):** `loop → sampleSupmeaFlowMeter → … → ModbusMasterTransaction → serviceNodeCommandsDuringSensorWait → serviceMqttPriorityCommands → mqttLoop → PubSubClient::loop → mqttCallback → handleGetTelemetryCommand → encodeEncryptedMessage → …`

### Appendix B — Kernel measurement configuration

FreeRTOS V10.3.1 (`tasks.c`, `queue.c`, `list.c`, `timers.c`, `portable/GCC/ARM_CM4F/port.c`, `portable/MemMang/heap_4.c`). Flags: `-mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard -Os -ffunction-sections -fdata-sections`. Link: `-specs=nano.specs -specs=nosys.specs -Wl,--gc-sections`. The test program creates one static and one dynamic task, a queue, a mutex, task notifications (task and ISR variants) and one software timer, then starts the scheduler. Flash and RAM were measured as the difference from the same program without the kernel.
