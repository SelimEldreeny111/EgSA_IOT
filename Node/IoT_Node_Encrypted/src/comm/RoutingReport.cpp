/** @file RoutingReport.cpp @brief Routing health, topology pages and traffic batches. */
#define APP_LOG_MODULE "ROUTE"
#include "../platform/DebugLog.h"
#include "RoutingReport.h"

#if APP_LORA_ROUTING && APP_HAS_LORA

#include "PacketCodec.h"
#include "../config/RuntimeConfig.h"
#include "../radio/LoraLink.h"
#include "../third_party/nanopb/pb_encode.h"

namespace RoutingReport
{
namespace
{
uint32_t secondsUntil(uint32_t nowMs, uint32_t atMs)
{
  const int32_t left = static_cast<int32_t>(atMs - nowMs);
  return left > 0 ? static_cast<uint32_t>(left) / 1000U : 0U;
}

bool routeLive(const Routing::ReverseRoute& r, uint32_t nowMs)
{
  return r.used && static_cast<int32_t>(r.expiresMs - nowMs) > 0;
}
} // namespace

bool fillHealth(Routing_Node& out, uint32_t nowMs)
{
  const Routing::Engine* engine = loraRoutingEngine();
  if (engine == nullptr) return false;
  const Routing::Stats& s = engine->stats();
  out = Routing_Node_init_zero;
  switch (engine->config().role)
  {
  case Routing::Role::Leaf: out.role = 1U; break;
  case Routing::Role::Router: out.role = 2U; break;
  case Routing::Role::Gateway: out.role = 3U; break;
  }
  out.parent = engine->hasParent() ? engine->parentAddress() : 0U;
  out.rank = engine->rank();
  out.gateway = engine->gatewayId();
  for (size_t i = 0; i < Routing::Engine::neighbourCapacity(); ++i)
  {
    const Routing::Neighbour& n = engine->neighbour(i);
    if (n.used && n.state == Routing::NeighbourState::Active) ++out.neighbours;
  }
  out.children = static_cast<uint32_t>(engine->childCount(nowMs));
  out.queue_peak = s.queuePeak;
  out.frames_sent = s.framesSent;
  out.retries = s.retries;
  out.transaction_failures = s.transactionFailures;
  out.forwarded = s.forwarded;
  out.dropped = s.dropQueueFull + s.dropNoRoute + s.dropHopLimit + s.dropExpired;
  out.parent_changes = s.parentChanges;
  out.duplicates = s.duplicates;
  return true;
}

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
namespace
{
// Worst-case plaintext sizes (nanopb *_size, +2 for tag and length) keep every
// page inside one encrypted envelope: 17-byte header, PKCS#7 padding.
constexpr size_t kEnvelopePlaintext = AppConfig::kCodecBufferSize - 17U - 16U;
constexpr size_t kTopologyFixedFields = 72U; // 11 scalar fields, worst case
static_assert(kTopologyFixedFields + Routing_Node_size + 2U +
              ROUTING_MAX_NEIGHBOURS * (Routing_Neighbour_size + 2U) +
              kRoutesOnFirstPage * (Routing_Route_size + 2U) <= kEnvelopePlaintext,
              "Topology page 0 exceeds one encrypted envelope");
static_assert(kTopologyFixedFields + kRoutesPerPage * (Routing_Route_size + 2U) <= kEnvelopePlaintext,
              "Topology page exceeds one encrypted envelope");
constexpr size_t kTrafficBudget = kEnvelopePlaintext - 40U;

struct RouteWindow
{
  uint32_t nowMs;
  size_t first; // index among live routes
  size_t count;
};

bool encodeNeighbours(pb_ostream_t* stream, const pb_field_t* field, void* const* arg)
{
  const Routing::Engine* engine = loraRoutingEngine();
  const uint32_t now = static_cast<const RouteWindow*>(*arg)->nowMs;
  for (size_t i = 0; i < Routing::Engine::neighbourCapacity(); ++i)
  {
    const Routing::Neighbour& n = engine->neighbour(i);
    if (!n.used) continue;
    Routing_Neighbour item = Routing_Neighbour_init_zero;
    item.address = n.address;
    item.rank = n.rank;
    item.parent = n.parent;
    item.active = n.state == Routing::NeighbourState::Active;
    item.heard_age_seconds = (now - n.lastHeardMs) / 1000U;
    item.failures = n.failures;
    item.accepting = n.accepting;
    if (!pb_encode_tag_for_field(stream, field) || !pb_encode_submessage(stream, Routing_Neighbour_fields, &item))
      return false;
  }
  return true;
}

bool encodeRoutes(pb_ostream_t* stream, const pb_field_t* field, void* const* arg)
{
  const RouteWindow& window = *static_cast<const RouteWindow*>(*arg);
  const Routing::Engine* engine = loraRoutingEngine();
  size_t live = 0;
  size_t written = 0;
  for (size_t i = 0; i < Routing::Engine::routeCapacity() && written < window.count; ++i)
  {
    const Routing::ReverseRoute& r = engine->route(i);
    if (!routeLive(r, window.nowMs)) continue;
    if (live++ < window.first) continue;
    Routing_Route item = Routing_Route_init_zero;
    item.origin = r.origin;
    item.next_hop = r.nextHop;
    item.direct = r.direct;
    item.sleepy = r.sleepy;
    item.expires_in_seconds = secondsUntil(window.nowMs, r.expiresMs);
    if (!pb_encode_tag_for_field(stream, field) || !pb_encode_submessage(stream, Routing_Route_fields, &item))
      return false;
    ++written;
  }
  return true;
}

struct TrafficWindow
{
  uint32_t nowMs;
  size_t count;
};

void toProto(const LoraTrafficRecord& r, uint32_t nowMs, Routing_TrafficRecord& out)
{
  out = Routing_TrafficRecord_init_zero;
  out.age_ms = nowMs - r.atMs;
  out.kind = r.kind;
  out.type = r.type;
  out.origin = r.origin;
  out.sequence = r.sequence;
  out.peer = r.peer;
  out.value = r.value;
  out.reason = r.reason;
  out.target = r.target;
}

bool encodeTraffic(pb_ostream_t* stream, const pb_field_t* field, void* const* arg)
{
  const TrafficWindow& window = *static_cast<const TrafficWindow*>(*arg);
  for (size_t i = 0; i < window.count; ++i)
  {
    LoraTrafficRecord record;
    if (!peekLoraTrafficRecord(i, record)) return false;
    Routing_TrafficRecord item;
    toProto(record, window.nowMs, item);
    if (!pb_encode_tag_for_field(stream, field) || !pb_encode_submessage(stream, Routing_TrafficRecord_fields, &item))
      return false;
  }
  return true;
}

} // namespace

size_t liveRouteCount(uint32_t nowMs)
{
  const Routing::Engine* engine = loraRoutingEngine();
  if (engine == nullptr) return 0U;
  size_t live = 0;
  for (size_t i = 0; i < Routing::Engine::routeCapacity(); ++i) live += routeLive(engine->route(i), nowMs) ? 1U : 0U;
  return live;
}

size_t topologyPages(size_t routes)
{
  if (routes <= kRoutesOnFirstPage) return 1U;
  return 1U + (routes - kRoutesOnFirstPage + kRoutesPerPage - 1U) / kRoutesPerPage;
}

bool encodeTopologyPage(size_t page, size_t pages, uint32_t sequence, uint64_t uptimeMs, uint32_t nowMs,
                        uint8_t* out, size_t capacity, size_t& length)
{
  const Routing::Engine* engine = loraRoutingEngine();
  if (engine == nullptr || page >= pages) return false;
  const size_t routes = liveRouteCount(nowMs);
  Gateway_Topology topology = Gateway_Topology_init_zero;
  topology.gateway_id = WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId);
  topology.network_id = engine->config().network;
  topology.uptime_seconds = uptimeMs / 1000U;
  topology.sequence = sequence;
  topology.page = static_cast<uint32_t>(page);
  topology.pages = static_cast<uint32_t>(pages);
  topology.air_rate_bps = loraAirRateBps();
  topology.hop_limit = engine->config().hopLimit;
  topology.beacon_interval_seconds = engine->config().beaconIntervalMs / 1000U;
  topology.queue_depth = static_cast<uint32_t>(engine->queueDepth());
  topology.route_count = static_cast<uint32_t>(routes);
  RouteWindow window = {nowMs, 0U, kRoutesOnFirstPage};
  if (page == 0U)
  {
    topology.has_health = fillHealth(topology.health, nowMs);
    topology.neighbours.funcs.encode = encodeNeighbours;
    topology.neighbours.arg = &window;
  }
  else
  {
    window.first = kRoutesOnFirstPage + (page - 1U) * kRoutesPerPage;
    window.count = kRoutesPerPage;
  }
  topology.routes.funcs.encode = encodeRoutes;
  topology.routes.arg = &window;
  return encodeEncryptedMessage(Gateway_Topology_fields, &topology, out, capacity, length);
}

bool encodeTrafficBatch(uint32_t batchSequence, uint64_t uptimeMs, uint32_t nowMs,
                        uint8_t* out, size_t capacity, size_t& length, size_t& taken)
{
  taken = 0U;
  size_t budget = 0U;
  const size_t available = loraTrafficRecordCount();
  // Take records while their exact encoded sizes fit one envelope.
  while (taken < available && taken < kMaxTrafficRecords)
  {
    LoraTrafficRecord record;
    if (!peekLoraTrafficRecord(taken, record)) break;
    Routing_TrafficRecord item;
    toProto(record, nowMs, item);
    size_t size = 0U;
    if (!pb_get_encoded_size(&size, Routing_TrafficRecord_fields, &item)) return false;
    if (budget + size + 2U > kTrafficBudget) break;
    budget += size + 2U;
    ++taken;
  }
  if (taken == 0U) return false;
  Gateway_Traffic traffic = Gateway_Traffic_init_zero;
  traffic.gateway_id = WIOT_ACTIVE_VALUE(APP_GATEWAY_ID, gatewayId);
  traffic.uptime_ms = uptimeMs;
  traffic.batch_sequence = batchSequence;
  traffic.lost_records = loraTrafficRecordsLost();
  TrafficWindow window = {nowMs, taken};
  traffic.records.funcs.encode = encodeTraffic;
  traffic.records.arg = &window;
  return encodeEncryptedMessage(Gateway_Traffic_fields, &traffic, out, capacity, length);
}
#endif // APP_ROLE == APP_ROLE_LORA_GATEWAY

} // namespace RoutingReport

#endif // APP_LORA_ROUTING && APP_HAS_LORA
