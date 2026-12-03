/**
 * @file RoutedLoraLink.cpp
 * @brief The LoraLink API on the routing core (APP_LORA_ROUTING 1).
 *
 * The application keeps calling sendLoraFrame()/receiveLoraFrame(); this file
 * runs the frame parser and Routing::Engine underneath (design sections 3-6):
 *  - sendLoraFrame() queues an uplink in the engine and returns at once;
 *    "sent" means accepted by the routing layer, which retries and reroutes.
 *  - receiveLoraFrame() returns commands (nodes) or complete uplinks (gateway).
 *  - Every LoRa API call pumps the UART and the engine, so a router keeps
 *    forwarding while the application is busy elsewhere in the loop.
 * Sequence-counter reservations live in the EEPROM image at
 * AppConfig::kRoutingCounterEepromAddress (flow scenario 9 fix).
 */
#define APP_LOG_MODULE "LORA"
#include "../platform/DebugLog.h"
#include "LoraLink.h"
#include "../config/AppConfig.h"
#include "../config/RuntimeConfig.h"
#include "../platform/Watchdog.h"
#include "../power/PowerManager.h"
#include "AS32_Config.h"
#if APP_ROUTING_BENCH_TOOLS
#include "../routing/BenchFilter.h"
#endif

#include <Arduino.h>
#include <EEPROM.h>
#include <new>
#include <string.h>

#if APP_LORA_ROUTING && APP_HAS_LORA

#if SERIAL_RX_BUFFER_SIZE < 269 || SERIAL_TX_BUFFER_SIZE < 269
#error "LoRa requires 269-byte-or-larger UART rings. Keep IoT_Node_Encrypted/build_opt.h with the sketch."
#endif

extern HardwareSerial SerialMon;
extern HardwareSerial SerialLoRa;

namespace
{
using Routing::Delivery;
using Routing::Engine;
using Routing::Event;
using Routing::EventKind;
using Routing::MessageType;

constexpr bool kGateway = APP_ROLE == APP_ROLE_LORA_GATEWAY;
// Gateway: complete uplinks up to 640 bytes. Nodes: commands only (<= 64 bytes).
constexpr size_t kInboundSlots = kGateway ? 4U : 3U;
constexpr size_t kInboundPayload = kGateway ? AppConfig::kCodecBufferSize : 96U;
constexpr size_t kTrafficSlots = kGateway ? 48U : 1U;
constexpr uint32_t kCounterMagic = 0x31435452UL; // "RTC1"

struct Inbound
{
  LoraPayloadType type;
  uint16_t source;
  uint16_t previousHop;
  uint8_t hopsUsed;
  uint16_t length;
  uint8_t payload[kInboundPayload];
};
Inbound g_inbound[kInboundSlots];
size_t g_inboundHead = 0;
size_t g_inboundCount = 0;

LoraTrafficRecord g_traffic[kTrafficSlots];
size_t g_trafficHead = 0;
size_t g_trafficCount = 0;
uint32_t g_trafficLost = 0;

struct CounterRecord
{
  uint32_t magic;
  uint32_t value[2];
  uint32_t checksum;
};
static_assert(AppConfig::kRoutingCounterEepromAddress + sizeof(CounterRecord) <= E2END + 1U,
              "Routing counters exceed the EEPROM image");

Routing::FrameParser g_parser;
uint32_t g_rng = 0;
Engine* g_engine = nullptr;
alignas(Engine) uint8_t g_engineStorage[sizeof(Engine)];

#if APP_ROUTING_BENCH_TOOLS
// Bench neighbour filter (bench test plan 1.1): frames from listed neighbours
// never reach the engine. Saved in EEPROM after the routing counters.
Routing::BenchFilter g_benchFilter;
uint32_t g_benchIgnored = 0;
static_assert(AppConfig::kRoutingBenchFilterEepromAddress >=
                  AppConfig::kRoutingCounterEepromAddress + static_cast<int>(sizeof(CounterRecord)),
              "Bench filter overlaps the routing counters");
static_assert(AppConfig::kRoutingBenchFilterEepromAddress + Routing::BenchFilter::kRecordLength <= E2END + 1U,
              "Bench filter exceeds the EEPROM image");

void loadBenchFilter()
{
  uint8_t record[Routing::BenchFilter::kRecordLength];
  eeprom_buffer_fill();
  for (size_t i = 0; i < sizeof(record); ++i)
    record[i] = eeprom_buffered_read_byte(AppConfig::kRoutingBenchFilterEepromAddress + i);
  (void)g_benchFilter.fromRecord(record); // blank or corrupt: empty filter
}

bool saveBenchFilter()
{
  uint8_t record[Routing::BenchFilter::kRecordLength];
  g_benchFilter.toRecord(record);
  for (size_t i = 0; i < sizeof(record); ++i)
    eeprom_buffered_write_byte(AppConfig::kRoutingBenchFilterEepromAddress + i, record[i]);
  eeprom_buffer_flush();
  eeprom_buffer_fill();
  for (size_t i = 0; i < sizeof(record); ++i)
    if (eeprom_buffered_read_byte(AppConfig::kRoutingBenchFilterEepromAddress + i) != record[i]) return false;
  return true;
}

void printBenchFilter(const char* note)
{
  char list[Routing::BenchFilter::kMaxEntries * 6U] = {};
  g_benchFilter.format(list, sizeof(list));
  SerialMon.print("route_bench_filter ignore=");
  SerialMon.print(list);
  SerialMon.print(" ignored=");
  SerialMon.print(static_cast<unsigned long>(g_benchIgnored));
  SerialMon.print(' ');
  SerialMon.println(note);
}
#endif

uint32_t fnv(const CounterRecord& r)
{
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&r);
  uint32_t hash = 2166136261UL;
  for (size_t i = 0; i < sizeof(r) - sizeof(r.checksum); ++i) hash = (hash ^ bytes[i]) * 16777619UL;
  return hash;
}

CounterRecord readCounters()
{
  CounterRecord r = {};
  uint8_t* bytes = reinterpret_cast<uint8_t*>(&r);
  eeprom_buffer_fill();
  for (size_t i = 0; i < sizeof(r); ++i)
    bytes[i] = eeprom_buffered_read_byte(AppConfig::kRoutingCounterEepromAddress + i);
  return r;
}


LoraPayloadType frameTypeOf(const Delivery& d)
{
  switch (d.type)
  {
  case MessageType::Status: return LoraPayloadType::StatusTelemetry;
  case MessageType::Command:
    return d.finalDestination == Routing::kBroadcastAddress ? LoraPayloadType::BroadcastCommand
                                                            : LoraPayloadType::Command;
  case MessageType::CommandResult: return LoraPayloadType::CommandResult; // published on <node>/cmd_result
  default: return LoraPayloadType::SystemTelemetry; // DATA carries Telemetry
  }
}

class FirmwareHost : public Routing::Host
{
public:
  uint32_t random32() override
  {
    // xorshift32, seeded from the chip UID, timing and ADC noise.
    if (g_rng == 0U) g_rng = HAL_GetUIDw0() ^ HAL_GetUIDw1() ^ HAL_GetUIDw2() ^ micros() ^ 0x9E3779B9UL;
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng ^ micros();
  }

  bool radioReady() override
  {
    // Listen before talk: idle module (AUX high), no frame arriving.
    return digitalRead(AppConfig::kLoraAuxPin) == HIGH && !g_parser.receiving() && SerialLoRa.available() == 0;
  }

  bool radioTransmit(const uint8_t* frame, size_t length) override
  {
    // The 512-byte UART ring takes a whole frame: the write never blocks.
    if (SerialLoRa.availableForWrite() < static_cast<int>(length)) return false;
    return SerialLoRa.write(frame, length) == length;
  }

  void deliver(const Delivery& d) override
  {
    if (g_inboundCount == kInboundSlots || d.length > kInboundPayload)
    {
      APP_LOG_EVENT_WARN("route_delivery_dropped origin=%u bytes=%lu reason=%s", d.origin,
          static_cast<unsigned long>(d.length), g_inboundCount == kInboundSlots ? "inbound_full" : "too_large");
      return;
    }
    Inbound& slot = g_inbound[(g_inboundHead + g_inboundCount) % kInboundSlots];
    slot.type = frameTypeOf(d);
    slot.source = d.origin;
    slot.previousHop = d.previousHop;
    slot.hopsUsed = static_cast<uint8_t>(g_engine->config().hopLimit - d.hopCount + 1U);
    slot.length = static_cast<uint16_t>(d.length);
    memcpy(slot.payload, d.payload, d.length);
    ++g_inboundCount;
  }

  bool canAcceptUplink(MessageType, uint16_t) override { return g_inboundCount < kInboundSlots; }

  uint32_t loadCounterReservation(uint8_t space) override
  {
    const CounterRecord r = readCounters();
    return (r.magic == kCounterMagic && r.checksum == fnv(r)) ? r.value[space & 1U] : 0U;
  }

  bool saveCounterReservation(uint8_t space, uint32_t value) override
  {
    CounterRecord r = readCounters();
    if (r.magic != kCounterMagic || r.checksum != fnv(r)) r = CounterRecord{kCounterMagic, {0U, 0U}, 0U};
    r.value[space & 1U] = value;
    r.checksum = fnv(r);
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&r);
    for (size_t i = 0; i < sizeof(r); ++i)
      eeprom_buffered_write_byte(AppConfig::kRoutingCounterEepromAddress + i, bytes[i]);
    eeprom_buffer_flush();
    const CounterRecord check = readCounters();
    if (memcmp(&check, &r, sizeof(r)) != 0)
    {
      APP_LOG_ERROR("route_counter_save_failed space=%u", space);
      return false;
    }
    return true;
  }

  void event(const Event& e) override
  {
    logEvent(e);
    if (!kGateway) return;
    // The gateway keeps the events the server's Routing tab shows.
    if (e.kind != EventKind::Delivered && e.kind != EventKind::Dropped && e.kind != EventKind::Duplicate &&
        e.kind != EventKind::FloodSent && e.kind != EventKind::FrameSent && e.kind != EventKind::TransactionFailed &&
        e.kind != EventKind::Expired)
      return;
    if (g_trafficCount == kTrafficSlots)
    {
      g_trafficHead = (g_trafficHead + 1U) % kTrafficSlots; // keep the newest
      --g_trafficCount;
      ++g_trafficLost;
    }
    LoraTrafficRecord& r = g_traffic[(g_trafficHead + g_trafficCount) % kTrafficSlots];
    r.atMs = millis();
    r.kind = static_cast<uint8_t>(e.kind);
    r.type = static_cast<uint8_t>(e.type);
    r.origin = e.origin;
    r.sequence = e.sequence;
    r.peer = e.peer;
    r.value = e.value;
    r.reason = static_cast<uint8_t>(e.reason);
    r.target = e.finalDestination;
    ++g_trafficCount;
  }

private:
  static void logEvent(const Event& e)
  {
    switch (e.kind)
    {
    case EventKind::ParentChanged:
      APP_LOG_EVENT("route_parent parent=%u rank=%u", e.peer, e.value);
      break;
    case EventKind::ParentLost:
      APP_LOG_EVENT_WARN("route_parent_lost parent=%u", e.peer);
      break;
    case EventKind::NeighbourInactive:
      APP_LOG_EVENT_WARN("route_neighbour_inactive neighbour=%u", e.peer);
      break;
    case EventKind::NeighbourActive:
      APP_LOG_EVENT("route_neighbour_active neighbour=%u rank=%u", e.peer, e.value);
      break;
    case EventKind::Dropped:
      APP_LOG_EVENT_WARN("route_drop origin=%u seq=%u type=%u peer=%u reason=%u", e.origin, e.sequence,
          static_cast<unsigned>(e.type), e.peer, static_cast<unsigned>(e.reason));
      break;
    case EventKind::Expired:
      APP_LOG_EVENT_WARN("route_expired origin=%u seq=%u type=%u", e.origin, e.sequence, static_cast<unsigned>(e.type));
      break;
    case EventKind::Delivered:
      APP_LOG_EVENT("route_rx origin=%u seq=%u type=%u via=%u hops_left=%u", e.origin, e.sequence,
          static_cast<unsigned>(e.type), e.peer, e.value);
      break;
    case EventKind::MailboxHeld:
    case EventKind::MailboxReleased:
      APP_LOG_EVENT("route_mailbox child=%u %s", e.peer, e.kind == EventKind::MailboxHeld ? "held" : "released");
      break;
    case EventKind::FloodSent:
      APP_LOG_EVENT("route_flood origin=%u seq=%u hops_left=%u", e.origin, e.sequence, e.value);
      break;
    default:
      break;
    }
  }
};

FirmwareHost g_host;

/** @brief Router role: build default, or the serial console setting (design 5.9). */
bool routerRole()
{
#if APP_ROLE == APP_ROLE_SENSOR_NODE
  return WIOT_ACTIVE_VALUE(APP_LORA_ROUTER, loraRouter) != 0;
#else
  return false;
#endif
}

/** @brief A routed sensor node in RTC_PERIODIC sleeps between reports (design 5.6). */
bool sleepyLeaf()
{
#if APP_ROLE == APP_ROLE_SENSOR_NODE
  return !routerRole() &&
      WIOT_ACTIVE_VALUE(APP_CONTROLLER_POWER_MODE, powerMode) == APP_COMPONENT_MODE_POWER_DOWN;
#else
  return false;
#endif
}

Routing::Config engineConfig()
{
  Routing::Config c;
  c.role = kGateway ? Routing::Role::Gateway : (routerRole() ? Routing::Role::Router : Routing::Role::Leaf);
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  c.address = static_cast<uint16_t>(WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId));
#else
  c.address = AppConfig::kNodeId;
#endif
  c.network = static_cast<uint8_t>(AppConfig::kLoraNetworkId & 0xFFU);
  c.hopLimit = static_cast<uint8_t>(WIOT_ACTIVE_VALUE(APP_ROUTING_HOP_LIMIT, routingHopLimit));
  c.beaconIntervalMs = static_cast<uint32_t>(WIOT_ACTIVE_VALUE(APP_ROUTING_BEACON_SECONDS, routingBeaconSeconds)) * 1000UL;
  // Airtime planning model scaled to the configured air data rate (design 6.2).
  c.airtimePerByteUs = 8000000UL / loraAirRateBps();
  c.airtimeBaseMs = 100UL * 2400UL / loraAirRateBps();
  if (c.airtimeBaseMs < 20U) c.airtimeBaseMs = 20U;
  c.sleepy = sleepyLeaf();
  // A sleeping node stays awake until its report is through (or given up): with
  // no route, three beacon intervals bound that time instead of ten minutes.
  if (c.sleepy) c.messageLifetimeMs = 3UL * c.beaconIntervalMs;
  return c;
}

bool g_pumping = false;
uint32_t g_lastBackgroundMs = 0;

void pump()
{
  // Re-entry guard: yield() may run while a pump is already on the stack.
  if (g_engine == nullptr || g_pumping) return;
  g_pumping = true;
  // Bounded per call: a full frame is 240 bytes.
  for (unsigned budget = 0; budget < 512U && SerialLoRa.available() > 0; ++budget)
  {
    const int value = SerialLoRa.read();
    if (value < 0) break;
    if (!g_parser.push(static_cast<uint8_t>(value), millis())) continue;
#if APP_ROUTING_BENCH_TOOLS
    if (g_benchFilter.ignoresFrame(g_parser.frame(), g_parser.frameLength()))
    {
      ++g_benchIgnored; // as if this neighbour were out of range
      continue;
    }
#endif
    g_engine->onFrame(g_parser.frame(), g_parser.frameLength(), millis());
  }
  g_engine->poll(millis());
  g_lastBackgroundMs = millis();
  g_pumping = false;
}

void enterNormalMode()
{
  digitalWrite(AppConfig::kLoraMd0Pin, LOW);
  digitalWrite(AppConfig::kLoraMd1Pin, LOW);
}

} // namespace

void initializeLoraLink()
{
  pinMode(AppConfig::kLoraMd0Pin, OUTPUT);
  pinMode(AppConfig::kLoraMd1Pin, OUTPUT);
  pinMode(AppConfig::kLoraAuxPin, INPUT);
  APP_DEBUG_ONLY(AS32Config::printConfigSummary(SerialMon));
  AS32Config::applyConfigurationIfEnabled(SerialLoRa, SerialMon, AppConfig::kLoraMd0Pin,
                                          AppConfig::kLoraMd1Pin, AppConfig::kLoraAuxPin);
  enterNormalMode();
  delay(5);
  SerialLoRa.begin(AS32Config::kUartBaudRate, AS32Config::kSerialMode);
  delay(100);
  g_parser.reset();
  if (g_engine != nullptr) return; // a radio restart keeps the routing state
#if APP_ROUTING_BENCH_TOOLS
  loadBenchFilter();
  printBenchFilter("bench_build=1");
#endif
  const Routing::Config config = engineConfig();
  g_engine = new (g_engineStorage) Engine(config, g_host);
  // After a scheduled Standby wake a sleeping node resumes with its parent and
  // counter (RTC backup DR18): it reports at once and writes no EEPROM.
  Routing::WarmState warm;
  const bool warmStart = config.sleepy && powerManagerResumedFromScheduledStandby() &&
      Routing::unpackWarmState(powerManagerRoutingWarmWord(), warm);
  if (warmStart) g_engine->begin(millis(), warm);
  else g_engine->begin(millis());
  if (config.sleepy) powerManagerSetRoutingWarmWord(0U); // used once: a later reset starts cold
  APP_LOG_EVENT("route_start role=%s address=%u network=%u air_bps=%lu hop_limit=%u beacon_s=%lu sleepy=%u warm=%u parent=%u",
      kGateway ? "gateway" : (config.role == Routing::Role::Router ? "router" : "sensor"), config.address, config.network,
      static_cast<unsigned long>(loraAirRateBps()), config.hopLimit,
      static_cast<unsigned long>(config.beaconIntervalMs / 1000UL), config.sleepy, warmStart,
      warmStart ? warm.parent : 0U);
}

void serviceLoraInput() { pump(); }

bool isLoraReceiveTransactionActive()
{
  pump();
  // Keep blocking modem work away while a frame arrives or an ACK is owed.
  return g_parser.receiving() || (g_engine != nullptr && g_engine->hasPendingAck());
}

bool loraCanStartTransmission()
{
  pump();
  // Gateway: take the next MQTT command only while the routing queue has room, so a
  // burst waits in the MQTT queue instead of failing (design 9, RoutingPools.h).
  return g_engine != nullptr && g_engine->queueDepth() < Routing::Engine::queueCapacity();
}

bool isLoraIdleForPowerDown()
{
  pump();
  if (g_engine == nullptr || g_engine->queueDepth() != 0U || g_engine->hasPendingAck() || g_parser.receiving() ||
      g_inboundCount != 0U)
    return false;
  // A sleeping node keeps listening for the short window after its ACKed report,
  // when its parent releases mailbox commands (design 5.6).
  return !g_engine->config().sleepy || !g_engine->wantsReceiver(millis());
}

bool prepareLoraForPowerDown(uint32_t timeoutMs)
{
  const uint32_t start = millis();
  while (!isLoraIdleForPowerDown())
  {
    // A delivered command must reach the application first.
    if (g_inboundCount != 0U || millis() - start >= timeoutMs) return false;
    serviceHardwareWatchdog();
    delay(2);
  }
  SerialLoRa.flush();
  if (!AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin, timeoutMs)) return false;
  if (g_engine->config().sleepy)
    powerManagerSetRoutingWarmWord(Routing::packWarmState(g_engine->warmState()));
  digitalWrite(AppConfig::kLoraMd0Pin, HIGH); // E32 sleep (mode 3)
  digitalWrite(AppConfig::kLoraMd1Pin, HIGH);
  return true;
}

bool prepareLoraForWakeOnRadio(uint32_t)
{
  return false; // wake-on-radio under routers is a later phase (design D9)
}

bool resumeLoraFromWakeOnRadio(uint32_t timeoutMs)
{
  enterNormalMode();
  delay(5);
  return AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin, timeoutMs);
}

bool sendLoraWakeCommand(LoraPayloadType type, const uint8_t* payload, size_t length)
{
  // Legacy gateway entry: only a broadcast has no target; unicasts use sendLoraCommandTo().
  if (type != LoraPayloadType::BroadcastCommand) return false;
  return sendLoraCommandTo(Routing::kBroadcastAddress, payload, length,
                           static_cast<uint32_t>(WIOT_ACTIVE_VALUE(APP_ROUTING_COMMAND_LIFETIME_SECONDS,
                               routingCommandLifetimeSeconds)) * 1000UL);
}

bool sendLoraCommandTo(uint16_t target, const uint8_t* payload, size_t length, uint32_t lifetimeMs)
{
  pump();
  if (g_engine == nullptr) return false;
  const bool queued = g_engine->sendDownlink(target, payload, length, lifetimeMs, millis());
  pump();
  return queued;
}

void forceLoraPowerDownPins()
{
  pinMode(AppConfig::kLoraMd0Pin, OUTPUT);
  pinMode(AppConfig::kLoraMd1Pin, OUTPUT);
  digitalWrite(AppConfig::kLoraMd0Pin, HIGH);
  digitalWrite(AppConfig::kLoraMd1Pin, HIGH);
}

bool sendLoraFrame(LoraPayloadType type, uint16_t, const uint8_t* payload, size_t payloadLength)
{
  pump();
  if (g_engine == nullptr) return false;
  MessageType routed = MessageType::Data;
  if (type == LoraPayloadType::StatusTelemetry) routed = MessageType::Status;
  else if (type == LoraPayloadType::CommandResult) routed = MessageType::CommandResult;
  else if (type != LoraPayloadType::SystemTelemetry) return false;
  const bool queued = g_engine->sendUplink(routed, payload, payloadLength, millis());
  pump();
  return queued;
}

bool receiveLoraFrame(LoraFrame& frame)
{
  pump();
  if (g_inboundCount == 0U) return false;
  const Inbound& slot = g_inbound[g_inboundHead];
  frame.type = slot.type;
  frame.sourceNodeId = slot.source;
  frame.previousHop = slot.previousHop;
  frame.hopsUsed = slot.hopsUsed;
  frame.payloadLength = slot.length;
  memcpy(frame.payload, slot.payload, slot.length);
  g_inboundHead = (g_inboundHead + 1U) % kInboundSlots;
  --g_inboundCount;
  return true;
}

const Routing::Engine* loraRoutingEngine() { return g_engine; }

uint32_t loraAirRateBps()
{
  static const uint32_t rates[] = {300U, 1200U, 2400U, 4800U, 9600U, 19200U};
  static_assert(AS32_AIR_RATE_CODE < sizeof(rates) / sizeof(rates[0]), "Unknown AS32 air rate code");
  return rates[AS32_AIR_RATE_CODE];
}

bool loraInboundPending()
{
  pump();
  return g_inboundCount != 0U;
}

size_t loraTrafficRecordCount() { return g_trafficCount; }

bool peekLoraTrafficRecord(size_t index, LoraTrafficRecord& record)
{
  if (index >= g_trafficCount) return false;
  record = g_traffic[(g_trafficHead + index) % kTrafficSlots];
  return true;
}

void dropLoraTrafficRecords(size_t count)
{
  if (count > g_trafficCount) count = g_trafficCount;
  g_trafficHead = (g_trafficHead + count) % kTrafficSlots;
  g_trafficCount -= count;
}

uint32_t loraTrafficRecordsLost() { return g_trafficLost; }

void serviceLoraBackground() { pump(); }

// delay() and the modem and MQTT libraries call yield() while they wait. In a
// routed build this keeps receiving, acknowledging and forwarding hops during
// RS485 reads and modem exchanges (design 6.1: no blocking on the radio path).
// Rate-limited to one engine pass per millisecond unless radio bytes wait.
extern "C" void yield(void)
{
  if (g_engine == nullptr || g_pumping) return;
  if (millis() == g_lastBackgroundMs && SerialLoRa.available() == 0) return;
  pump();
}

void printLoraFrameSummary(const LoraFrame& frame, const char* prefix)
{
  (void)frame;
  (void)prefix;
  APP_LOG_INFO("%s source=%u type=%s(%u) bytes=%lu via=%u hops=%u", prefix, frame.sourceNodeId,
      WiotDebug::frameName(static_cast<uint8_t>(frame.type)), static_cast<unsigned>(frame.type),
      static_cast<unsigned long>(frame.payloadLength), frame.previousHop, frame.hopsUsed);
}

void printLoraDiagnostics()
{
  if (g_engine == nullptr) return;
  const Routing::Stats& s = g_engine->stats();
  (void)s;
  APP_LOG_INFO("route_stats parent=%u rank=%u neighbours=%u queue=%u sent=%lu rx=%lu retries=%lu forwarded=%lu "
               "delivered=%lu drops=%lu/%lu/%lu parent_changes=%lu traffic_lost=%lu",
      g_engine->parentAddress(), g_engine->rank(), static_cast<unsigned>(g_engine->neighbourCount()),
      static_cast<unsigned>(g_engine->queueDepth()), static_cast<unsigned long>(s.framesSent),
      static_cast<unsigned long>(s.framesReceived), static_cast<unsigned long>(s.retries),
      static_cast<unsigned long>(s.forwarded), static_cast<unsigned long>(s.delivered),
      static_cast<unsigned long>(s.dropQueueFull), static_cast<unsigned long>(s.dropNoRoute),
      static_cast<unsigned long>(s.dropExpired), static_cast<unsigned long>(s.parentChanges),
      static_cast<unsigned long>(g_trafficLost));
#if APP_ROUTING_BENCH_TOOLS
  static uint32_t s_reportedIgnored = 0;
  if (g_benchIgnored != s_reportedIgnored)
  {
    s_reportedIgnored = g_benchIgnored;
    printBenchFilter("bench_build=1");
  }
#endif
}

#if APP_ROUTING_BENCH_TOOLS
bool loraBenchCommand(const char* line)
{
  const Routing::BenchFilter before = g_benchFilter;
  switch (g_benchFilter.command(line))
  {
  case Routing::BenchFilter::Command::NotACommand:
    return false;
  case Routing::BenchFilter::Command::Shown:
    printBenchFilter("bench_build=1");
    return true;
  case Routing::BenchFilter::Command::Invalid:
    SerialMon.println("route_bench_filter rejected: use \"ignore\", \"ignore none\" or \"ignore <address> ...\" "
                      "(addresses 1-1022, up to 8)");
    return true;
  case Routing::BenchFilter::Command::Changed:
    break;
  }
  if (!saveBenchFilter())
  {
    g_benchFilter = before; // keep RAM and EEPROM in step
    SerialMon.println("route_bench_filter save_failed: filter unchanged");
    return true;
  }
  g_benchIgnored = 0;
  printBenchFilter("saved=1");
  return true;
}
#endif

#endif // APP_LORA_ROUTING && APP_HAS_LORA
