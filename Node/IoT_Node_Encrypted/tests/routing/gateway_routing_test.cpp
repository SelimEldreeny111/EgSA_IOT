/**
 * @file gateway_routing_test.cpp
 * @brief The production gateway loop (GatewayApp.cpp) with APP_LORA_ROUTING 1.
 *
 * The routed LoRa link is replaced by a scripted inbound queue and a command
 * log; the routing engine, RoutingReport and the protobuf schema are real.
 * Checks: commands leave through the routing core with the right target and
 * remaining lifetime and never block the radio; a full reply table does not
 * stall the tree when the server sends no receipts; nothing is lost while MQTT
 * is down; traffic batches and topology snapshots are published on the
 * gateway topics and never ahead of node uplinks.
 */
#include "../../src/app/GatewayApp.h"
#include "../../src/comm/GatewayDelivery.h"
#include "../../src/comm/RoutingReport.h"
#include "../../src/radio/LoraLink.h"
#include "../../src/third_party/nanopb/pb_decode.h"
#include "../../src/third_party/nanopb/pb_encode.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

uint32_t testTick = 0;
HardwareSerial SerialMon;
const char kMqttCompanyTopicPrefix[] = "wiot/Company_1/Region_1";

namespace {
int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& name, const std::string& detail = "")
{
    std::printf("%s %s%s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.empty() ? "" : ("  [" + detail + "]").c_str());
    (ok ? g_pass : g_fail)++;
}

class QuietHost : public Routing::Host {
public:
    uint32_t random32() override { return state_ = state_ * 1664525U + 1013904223U; }
    bool radioReady() override { return true; }
    bool radioTransmit(const uint8_t*, size_t) override { return true; }
    void deliver(const Routing::Delivery&) override {}
private:
    uint32_t state_ = 7U;
};
QuietHost g_host;
std::unique_ptr<Routing::Engine> g_engine;

struct SentCommand { uint16_t target; uint32_t lifetimeMs; size_t length; uint32_t at; };
struct Published { std::string topic; std::vector<uint8_t> bytes; uint32_t at; bool retained; };

bool g_online = true;
std::deque<LoraFrame> g_inbound;
std::deque<GatewayCommand> g_commands;
std::vector<SentCommand> g_sent;
std::vector<GatewayDeliveryPhase> g_completed;
std::vector<Published> g_published;
std::deque<LoraTrafficRecord> g_traffic;
unsigned g_publishWhileUplinkWaiting = 0;

LoraFrame reply(uint16_t node, uint32_t request)
{
    LoraFrame f{};
    f.type = LoraPayloadType::SystemTelemetry;
    f.sourceNodeId = node;
    f.previousHop = 101;
    f.hopsUsed = 2;
    f.payload[0] = static_cast<uint8_t>(node);
    memcpy(f.payload + 1, &request, sizeof(request));
    f.payloadLength = 5;
    return f;
}

LoraFrame status(uint16_t node)
{
    LoraFrame f{};
    f.type = LoraPayloadType::StatusTelemetry;
    f.sourceNodeId = node;
    f.payload[0] = static_cast<uint8_t>(node);
    f.payloadLength = 1;
    return f;
}

void queueCommand(uint16_t node, uint32_t request, bool broadcast, uint32_t receivedAgoMs)
{
    GatewayCommand c{};
    c.proof.node_id = node;
    c.proof.request_id = request;
    c.proof.wire_bytes = 49;
    c.broadcast = broadcast;
    c.receivedMs = testTick - receivedAgoMs;
    g_commands.push_back(c);
}

size_t publishedOn(const char* suffix, uint32_t since = 0)
{
    size_t n = 0;
    for (const auto& p : g_published)
        if (p.at >= since && p.topic.size() >= strlen(suffix) &&
            p.topic.compare(p.topic.size() - strlen(suffix), strlen(suffix), suffix) == 0) ++n;
    return n;
}

void runFor(uint32_t ms, uint32_t step = 10U)
{
    for (uint32_t end = testTick + ms; testTick < end; testTick += step) gatewayLoop();
}
} // namespace

// ---- Firmware seams (watchdog, MQTT, delivery queue) ----
void serviceHardwareWatchdog() {}
void watchdogDelay(uint32_t ms) { testTick += ms; }
void reportHardwareWatchdogStatus() {}
uint32_t hardwareWatchdogResetCount() { return 0; }
uint32_t powerResetCount() { return 0; }
void initializeMqttTransport() {}
bool connectNetwork() { return true; }
void initializeMqttClient() {}
bool ensureMqttConnection() { return g_online; }
void mqttLoop() {}
void serviceGatewayMqttIntake() {}
bool mqttCommandWorkPending() { return !g_commands.empty(); }
bool isAsyncPublishBusy() { return false; }
uint32_t g_generation = 1;
uint32_t mqttConnectionGeneration() { return g_generation; }
const GatewayCommand* gatewayPendingCommand() { return g_commands.empty() ? nullptr : &g_commands.front(); }
void completeGatewayCommand(GatewayDeliveryPhase phase)
{
    g_completed.push_back(phase);
    g_commands.pop_front();
}
bool takeGatewayReceipt(Gateway_Delivery&) { return false; } // v1.31 server: no receipts
void serviceGatewayDeliveryEvents() {}
void reportGatewayReply(const Gateway_Delivery&) {}
bool encodeEncryptedMessage(const pb_msgdesc_t* fields, const void* src, uint8_t* out, size_t capacity, size_t& length)
{
    pb_ostream_t stream = pb_ostream_from_buffer(out, capacity);
    if (!pb_encode(&stream, fields, src)) return false;
    length = stream.bytes_written;
    return 17U + length + 16U - length % 16U <= capacity;
}
bool decodeEncryptedTelemetryPayload(const uint8_t* payload, size_t length, Telemetry& t)
{
    if (length != 5) return false;
    t.node_id = payload[0];
    memcpy(&t.command_ack_request_id, payload + 1, sizeof(uint32_t));
    return true;
}
bool publishMqttPayload(const char* topic, const uint8_t* payload, size_t length)
{
    if (!g_online) return false;
    const bool gatewayTopic = strstr(topic, "/gateway/7/") != nullptr;
    if (gatewayTopic && !g_inbound.empty()) ++g_publishWhileUplinkWaiting;
    g_published.push_back({topic, std::vector<uint8_t>(payload, payload + length), testTick, false});
    return true;
}
bool publishMqttPayloadRetained(const char* topic, const uint8_t* payload, size_t length)
{
    if (!publishMqttPayload(topic, payload, length)) return false;
    g_published.back().retained = true;
    return true;
}

// ---- Routed LoRa link seam (RoutedLoraLink.cpp) ----
void initializeLoraLink()
{
    Routing::Config c;
    c.role = Routing::Role::Gateway;
    c.address = APP_GATEWAY_ID;
    c.network = 9;
    g_engine.reset(new Routing::Engine(c, g_host));
    g_engine->begin(testTick);
}
void serviceLoraInput() {}
bool isLoraReceiveTransactionActive() { return false; }
bool loraCanStartTransmission() { return true; }
bool receiveLoraFrame(LoraFrame& frame)
{
    if (g_inbound.empty()) return false;
    frame = g_inbound.front();
    g_inbound.pop_front();
    return true;
}
bool loraInboundPending() { return !g_inbound.empty(); }
bool sendLoraCommandTo(uint16_t target, const uint8_t*, size_t length, uint32_t lifetimeMs)
{
    g_sent.push_back({target, lifetimeMs, length, testTick});
    return true;
}
bool sendLoraWakeCommand(LoraPayloadType, const uint8_t*, size_t) { return false; }
const Routing::Engine* loraRoutingEngine() { return g_engine.get(); }
uint32_t loraAirRateBps() { return 4800U; }
size_t loraTrafficRecordCount() { return g_traffic.size(); }
bool peekLoraTrafficRecord(size_t index, LoraTrafficRecord& record)
{
    if (index >= g_traffic.size()) return false;
    record = g_traffic[index];
    return true;
}
void dropLoraTrafficRecords(size_t count)
{
    while (count-- && !g_traffic.empty()) g_traffic.pop_front();
}
uint32_t loraTrafficRecordsLost() { return 0; }
void printLoraDiagnostics() {}
void printLoraFrameSummary(const LoraFrame&, const char*) {}

int main()
{
    gatewaySetup();
    runFor(1000);
    check(publishedOn("/gateway/7/topology") == 1U, "first topology snapshot after boot",
          std::to_string(publishedOn("/gateway/7/topology")));

    // 1. Commands go through the routing core: target, remaining lifetime, no radio owner.
    queueCommand(12, 501, false, 4000U);
    queueCommand(0, 502, true, 0U);
    g_inbound.push_back(status(13));
    runFor(200);
    const bool unicastOk = g_sent.size() == 2U && g_sent[0].target == 12U && g_sent[0].length == 49U &&
                           g_sent[0].lifetimeMs == APP_ROUTING_COMMAND_LIFETIME_SECONDS * 1000UL - 4000U;
    // The broadcast leaves on a later loop pass, so a few milliseconds of its lifetime are used.
    const bool broadcastOk = g_sent.size() == 2U && g_sent[1].target == Routing::kBroadcastAddress &&
                             g_sent[1].lifetimeMs <= APP_ROUTING_COMMAND_LIFETIME_SECONDS * 1000UL &&
                             g_sent[1].lifetimeMs + 100U >= APP_ROUTING_COMMAND_LIFETIME_SECONDS * 1000UL;
    check(unicastOk, "unicast command: target and remaining lifetime");
    check(broadcastOk, "broadcast command: 0x3FF, lifetime counted from MQTT arrival",
          g_sent.size() == 2U ? std::to_string(g_sent[1].lifetimeMs) : "");
    check(g_completed.size() == 2U && g_completed[0] == GatewayDispatched && g_completed[1] == GatewayDispatched,
          "both commands reported dispatched");
    check(publishedOn("/13/status") == 1U, "uplinks keep flowing while commands are in the tree");

    // 2. Twenty replies, no server receipts (v1.31): the eight-slot reply table must not stall the tree.
    for (uint32_t r = 0; r < 20U; ++r) g_inbound.push_back(reply(static_cast<uint16_t>(20U + r), 1000U + r));
    runFor(3000);
    std::set<uint32_t> replyNodes;
    for (const auto& p : g_published)
        if (p.topic.find("/data") != std::string::npos) replyNodes.insert(p.bytes[0]);
    check(g_inbound.empty() && replyNodes.size() == 20U, "20 replies drained and published without receipts",
          "published_nodes=" + std::to_string(replyNodes.size()));
    check(g_publishWhileUplinkWaiting == 0U, "gateway topics never published while an uplink waits");

    // 3. MQTT down: nothing is reclaimed or lost; everything leaves after reconnect.
    g_online = false;
    const size_t before = g_published.size();
    for (uint32_t r = 0; r < 12U; ++r) g_inbound.push_back(reply(static_cast<uint16_t>(60U + r), 2000U + r));
    runFor(5000);
    const size_t waiting = g_inbound.size();
    check(waiting == 12U - 8U, "offline: eight replies held, the rest wait in the radio queue",
          "waiting=" + std::to_string(waiting));
    g_online = true;
    runFor(15000);
    std::set<uint32_t> offlineNodes;
    for (size_t i = before; i < g_published.size(); ++i)
        if (g_published[i].topic.find("/data") != std::string::npos) offlineNodes.insert(g_published[i].bytes[0]);
    size_t offlineDelivered = 0;
    for (uint32_t n = 60U; n < 72U; ++n) offlineDelivered += offlineNodes.count(n);
    check(g_inbound.empty() && offlineDelivered == 12U, "after reconnect all 12 offline replies are published",
          std::to_string(offlineDelivered));

    // 4. Traffic: batched on the gateway topic within the spacing, removed only after publishing.
    const uint32_t trafficStart = testTick;
    for (uint16_t i = 0; i < 5U; ++i)
        g_traffic.push_back({testTick, 7U, 1U, static_cast<uint16_t>(30U + i), i, 101U, 5U, 0U, 0U});
    runFor(2500);
    size_t trafficRecords = 0;
    for (const auto& p : g_published) {
        if (p.at < trafficStart || p.topic != "wiot/Company_1/Region_1/gateway/7/traffic") continue;
        Gateway_Traffic t = Gateway_Traffic_init_zero;
        size_t count = 0;
        t.records.funcs.decode = [](pb_istream_t* s, const pb_field_t*, void** arg) {
            Routing_TrafficRecord item = Routing_TrafficRecord_init_zero;
            ++*static_cast<size_t*>(*arg);
            return pb_decode(s, Routing_TrafficRecord_fields, &item);
        };
        t.records.arg = &count;
        pb_istream_t in = pb_istream_from_buffer(p.bytes.data(), p.bytes.size());
        if (pb_decode(&in, Gateway_Traffic_fields, &t)) trafficRecords += count;
    }
    check(trafficRecords == 5U && g_traffic.empty(), "traffic batch published and dropped from the ring",
          std::to_string(trafficRecords));
    g_online = false;
    g_traffic.push_back({testTick, 7U, 1U, 40U, 9U, 101U, 5U, 0U, 0U});
    runFor(3000);
    check(g_traffic.size() == 1U, "offline: traffic records stay queued");
    g_online = true;
    runFor(3000);
    check(g_traffic.empty(), "traffic leaves after reconnect");

    // 5. Topology: one snapshot per APP_ROUTING_TOPOLOGY_SECONDS when nothing changes.
    const uint32_t topologyStart = testTick;
    runFor(APP_ROUTING_TOPOLOGY_SECONDS * 1000UL * 2U + 1000U, 100U);
    const size_t snapshots = publishedOn("/gateway/7/topology", topologyStart);
    check(snapshots == 2U, "periodic topology snapshots", std::to_string(snapshots));
    check(publishedOn("/gateway/7/status") > 0U, "heartbeat still published between reports");

    // 6. Presence: "online" (retained) once per MQTT connection; the will says "offline".
    auto presences = [] {
        size_t n = 0;
        for (const auto& p : g_published)
            n += p.topic == "wiot/Company_1/Region_1/gateway/7/presence" && p.retained &&
                 std::string(p.bytes.begin(), p.bytes.end()) == "online";
        return n;
    };
    check(presences() == 1U, "presence \"online\" published once, retained", std::to_string(presences()));
    ++g_generation;                                  // the gateway reconnects
    runFor(2000);
    check(presences() == 2U, "and again after each reconnection", std::to_string(presences()));

    // 7. Heartbeat: retained, with the routing engine's health.
    const Published* heartbeat = nullptr;
    for (const auto& p : g_published)
        if (p.topic == "wiot/Company_1/Region_1/gateway/7/status") heartbeat = &p;
    Gateway_Status hb = Gateway_Status_init_zero;
    bool decoded = false;
    if (heartbeat) {
        pb_istream_t in = pb_istream_from_buffer(heartbeat->bytes.data(), heartbeat->bytes.size());
        decoded = pb_decode(&in, Gateway_Status_fields, &hb);
    }
    check(heartbeat && heartbeat->retained && decoded && hb.has_routing && hb.routing.role == 3U &&
          hb.gateway_id == APP_GATEWAY_ID, "heartbeat is retained and carries the gateway's routing health");

    // 8. Command results leave on <node>/cmd_result.
    LoraFrame result = reply(90, 4242);   // a node that sent nothing before
    result.type = LoraPayloadType::CommandResult;
    g_inbound.push_back(result);
    runFor(1000);
    check(publishedOn("/90/cmd_result") == 1U && publishedOn("/90/data") == 0U,
          "a routed command result is published on <node>/cmd_result",
          std::to_string(publishedOn("/90/cmd_result")) + " on cmd_result, " + std::to_string(publishedOn("/90/data")) + " on data");

    std::printf("%s %d checks passed, %d failed\n", g_fail ? "FAIL" : "PASS", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
