/**
 * @file PowerManager.h
 * @brief Coordinated component power policy and RTC-standby state machine.
 */
#ifndef POWER_MANAGER_H
#define POWER_MANAGER_H
#include <stdint.h>
// Must be called at the very start of setup(), before the IWDG is armed.
// A valid pending sleep request enters STM32 Standby and does not return.
// Invalid, expired, and completed requests are cleared safely.
void powerManagerEarlyBoot();

// Called after normal setup. It reports every component policy and, in
// low-power controller modes, makes the first periodic sample immediately due.
void initializePowerManagerAfterSetup();

/** @brief Check whether a new acquisition cycle may start. @return False while the post-delivery command window or standby transition is active. */
bool powerManagerAllowsSensorWork();

/** @brief Keep schedule-driven remote mode active until a full snapshot finishes.
 * @param active True while the cooperative multi-sensor polling cycle is active.
 * @note Also guards unfinished sensor snapshots in schedule-driven LoRa WOR.
 * No effect on other controller modes.
 */
void notifyPowerManagerSensorCycle(bool active);

/** @brief Report a scheduled local transport outcome to the sleep FSM.
 * @param delivered True after LoRa link acceptance or a full MQTT driver write.
 * @warning MQTT QoS-0 acceptance is not confirmation of server receipt.
 */
void notifyPowerManagerTelemetryResult(bool delivered);

/** @brief Advance the non-blocking command window and standby preparation. */
void servicePowerManager();

/** @brief Accept a timed WAKE lease in REMOTE_WAKE, RTC_QUEUED or LORA_WOR_STOP.
 * Queued mode accepts it only while awake; it cannot interrupt Standby.
 * @param seconds 1..86400 seconds, or 0 for the compile-time default.
 * @param requestId Nonzero correlation ID; an active identical retry is re-ACKed
 * without timer extension. 0 is the legacy/manual non-deduplicated command.
 * @return false for unsupported mode, invalid duration or rejected duplicate;
 * the existing phase is not changed.
 */
bool requestRemoteWake(uint64_t seconds, uint32_t requestId = 0U);

// Reachable-idle still services the radio, MQTT keepalive and watchdog.
bool powerManagerShouldRunApplication();
// WFI only: UART/SysTick clocks stay enabled; no Standby/reset or ISR watchdog feed.
void powerManagerIdleCpu();

// Wire modes: 1=NORMAL, 2=RTC_PERIODIC, 3=REMOTE_WAKE, 4=RTC_QUEUED,
// 5=LORA_WOR_STOP (0=legacy unknown). These differ from config macro values.
uint32_t powerManagerMode();
// Wire values: state 1=ACTIVE, 2=REACHABLE_IDLE (0=legacy unknown).
uint32_t powerManagerState();
// Rounded-up seconds remaining at the time of query, not an arrival guarantee.
uint32_t powerManagerWakeRemainingSeconds();
// Last accepted WAKE ID retained in RAM; not durable replay protection.
uint32_t powerManagerWakeRequestId();

/** @brief True after a scheduled RTC wake from Standby: only then is the routing warm word valid. */
bool powerManagerResumedFromScheduledStandby();
/**
 * @brief RTC backup register DR18, owned by the routed LoRa link (design 5.6): the
 * parent and sequence counter a sleeping node keeps across Standby. The sleep
 * handoff derives its duration from deadline - request instead of storing it here.
 */
uint32_t powerManagerRoutingWarmWord();
void powerManagerSetRoutingWarmWord(uint32_t word);

#endif
