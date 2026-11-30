/**
 * @file report_test.cpp
 * @brief The gateway's routing reports (RoutingReport.cpp) on a simulated network.
 *
 * A 6-router, 36-sensor tree runs on the real Routing::Engine in the network
 * simulator. The production RoutingReport code then encodes the gateway's
 * topology pages, traffic batches and the routing block of STATUS with the
 * real nanopb schema; this test decodes them and compares with the engine.
 * Every message must fit one encrypted envelope (AppConfig::kCodecBufferSize).
 */
#include "RoutingSim.h"

#include "../../src/comm/RoutingReport.h"
#include "../../src/radio/LoraLink.h"
#include "../../src/third_party/nanopb/pb_decode.h"
#include "../../src/third_party/nanopb/pb_encode.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

uint32_t testTick = 0;
HardwareSerial SerialMon;

namespace {
constexpr uint16_t kGateway = APP_GATEWAY_ID; // 7 in the gateway test configuration
Sim::Network* g_net = nullptr;
std::deque<LoraTrafficRecord> g_traffic;
uint32_t g_lost = 0;
size_t g_lastEnvelope = 0;
int g_pass = 0, g_fail = 0;
/// Encoded messages written by --write for the server's Python decoder test.
std::map<std::string, std::string> g_vectors;

void keep(const std::string& name, const uint8_t* bytes, size_t length)
{
    static const char* digits = "0123456789abcdef";
    std::string hex;
    for (size_t i = 0; i < length; ++i) { hex += digits[bytes[i] >> 4]; hex += digits[bytes[i] & 15]; }
    g_vectors[name] = hex;
}

void check(bool ok, const std::string& name, const std::string& detail = "")
{
    std::printf("%s %s%s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.empty() ? "" : ("  [" + detail + "]").c_str());
    (ok ? g_pass : g_fail)++;
}
} // namespace

// ---- Production seams provided by the firmware (RoutedLoraLink.cpp, PacketCodec.cpp) ----
const Routing::Engine* loraRoutingEngine() { return g_net ? &g_net->engine(kGateway) : nullptr; }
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
uint32_t loraTrafficRecordsLost() { return g_lost; }

/** Plaintext stand-in for the AES envelope with the same size rule (17-byte header, PKCS#7). */
bool encodeEncryptedMessage(const pb_msgdesc_t* fields, const void* src, uint8_t* out, size_t capacity, size_t& length)
{
    uint8_t plain[AppConfig::kCodecBufferSize];
    pb_ostream_t stream = pb_ostream_from_buffer(plain, sizeof(plain));
    if (!pb_encode(&stream, fields, src)) return false;
    const size_t padded = stream.bytes_written + 16U - stream.bytes_written % 16U;
    if (padded > sizeof(plain) || 17U + padded > capacity) return false;
    memcpy(out, plain, stream.bytes_written);
    length = stream.bytes_written;
    g_lastEnvelope = 17U + padded;
    return true;
}

namespace {
template <typename T>
bool collect(pb_istream_t* stream, const pb_field_t*, void** arg, const pb_msgdesc_t* fields)
{
    T item = {};
    if (!pb_decode(stream, fields, &item)) return false;
    static_cast<std::vector<T>*>(*arg)->push_back(item);
    return true;
}
bool collectNeighbour(pb_istream_t* s, const pb_field_t* f, void** a) { return collect<Routing_Neighbour>(s, f, a, Routing_Neighbour_fields); }
bool collectRoute(pb_istream_t* s, const pb_field_t* f, void** a) { return collect<Routing_Route>(s, f, a, Routing_Route_fields); }
bool collectRecord(pb_istream_t* s, const pb_field_t* f, void** a) { return collect<Routing_TrafficRecord>(s, f, a, Routing_TrafficRecord_fields); }

Routing::Config baseConfig()
{
    Routing::Config c;
    c.network = 9;
    return c;
}

void buildTree(Sim::Network& net)
{
    net.add(kGateway, Routing::Role::Gateway, baseConfig());
    for (uint16_t r = 0; r < 6; ++r) {
        const uint16_t router = static_cast<uint16_t>(101 + r);
        net.add(router, Routing::Role::Router, baseConfig());
        net.link(kGateway, router);
        for (uint16_t l = 0; l < 6; ++l) {
            const uint16_t leaf = static_cast<uint16_t>(1 + r * 6 + l);
            const size_t index = net.add(leaf, Routing::Role::Leaf, baseConfig());
            net.nodes[index]->statusPeriodMs = 120000U;
            net.link(router, leaf);
        }
    }
}

void testTopology(Sim::Network& net)
{
    const Routing::Engine& gw = net.engine(kGateway);
    const uint32_t now = net.now;
    testTick = now;
    std::set<std::pair<uint32_t, uint32_t>> expected;
    for (size_t i = 0; i < Routing::Engine::routeCapacity(); ++i) {
        const Routing::ReverseRoute& r = gw.route(i);
        if (r.used && static_cast<int32_t>(r.expiresMs - now) > 0) expected.insert({r.origin, r.nextHop});
    }
    const size_t live = RoutingReport::liveRouteCount(now);
    const size_t pages = RoutingReport::topologyPages(live);
    check(live == expected.size() && live >= 40U, "gateway learned the tree's reverse routes",
          "routes=" + std::to_string(live));
    check(pages == 1U + (live - RoutingReport::kRoutesOnFirstPage + RoutingReport::kRoutesPerPage - 1U) /
                           RoutingReport::kRoutesPerPage, "page count", std::to_string(pages));

    std::set<std::pair<uint32_t, uint32_t>> seen;
    size_t duplicates = 0, largest = 0, neighbourCount = 0;
    bool fieldsOk = true, health = false;
    for (size_t page = 0; page < pages; ++page) {
        uint8_t buffer[AppConfig::kCodecBufferSize];
        size_t length = 0;
        const bool encoded = RoutingReport::encodeTopologyPage(page, pages, 41U, 3600000U, now, buffer, sizeof(buffer), length);
        check(encoded, "topology page " + std::to_string(page) + " fits one envelope",
              "envelope=" + std::to_string(g_lastEnvelope));
        if (!encoded) continue;
        if (page < 2U) keep("topology_page" + std::to_string(page), buffer, length);
        if (g_lastEnvelope > largest) largest = g_lastEnvelope;
        std::vector<Routing_Neighbour> neighbours;
        std::vector<Routing_Route> routes;
        Gateway_Topology t = Gateway_Topology_init_zero;
        t.neighbours.funcs.decode = collectNeighbour;
        t.neighbours.arg = &neighbours;
        t.routes.funcs.decode = collectRoute;
        t.routes.arg = &routes;
        pb_istream_t in = pb_istream_from_buffer(buffer, length);
        if (!pb_decode(&in, Gateway_Topology_fields, &t)) { check(false, "topology decodes"); continue; }
        fieldsOk = fieldsOk && t.gateway_id == kGateway && t.network_id == 9U && t.sequence == 41U &&
                   t.page == page && t.pages == pages && t.air_rate_bps == 4800U && t.hop_limit == 6U &&
                   t.beacon_interval_seconds == 90U && t.route_count == live && t.uptime_seconds == 3600U;
        if (page == 0) {
            health = t.has_health && t.health.role == 3U && t.health.rank == 0U && t.health.gateway == kGateway;
            neighbourCount = neighbours.size();
        } else if (!neighbours.empty() || t.has_health) {
            fieldsOk = false;
        }
        for (const auto& r : routes) {
            if (!seen.insert({r.origin, r.next_hop}).second) ++duplicates;
            if (r.expires_in_seconds == 0U || r.expires_in_seconds > 1800U) fieldsOk = false;
        }
    }
    check(fieldsOk, "topology header fields on every page");
    check(health, "page 0 carries the gateway's health (role 3, rank 0)");
    check(neighbourCount == 6U, "page 0 lists the six routers", std::to_string(neighbourCount));
    check(seen == expected && duplicates == 0U, "pages list every live route once",
          "listed=" + std::to_string(seen.size()) + " duplicates=" + std::to_string(duplicates));
    std::printf("INFO topology routes=%zu pages=%zu largest_envelope=%zu bytes\n", live, pages, largest);
}

void testTraffic()
{
    // Worst-case field values: every record at its largest encoded size.
    g_traffic.clear();
    g_lost = 0xFFFFFFFFU;
    testTick = 0xFFFFFFF0U;
    for (unsigned i = 0; i < 48U; ++i)
        g_traffic.push_back({static_cast<uint32_t>(i), static_cast<uint8_t>(i % 21U), 6U, 1022U,
                             static_cast<uint16_t>(65535U - i), 1022U, 255U, 7U, 1023U});
    std::vector<Routing_TrafficRecord> all;
    size_t batches = 0, largest = 0;
    bool ok = true;
    while (!g_traffic.empty() && batches < 10U) {
        uint8_t buffer[AppConfig::kCodecBufferSize];
        size_t length = 0, taken = 0;
        if (!RoutingReport::encodeTrafficBatch(static_cast<uint32_t>(batches + 1U), 123456789012ULL, testTick, buffer,
                                               sizeof(buffer), length, taken)) { ok = false; break; }
        if (g_lastEnvelope > largest) largest = g_lastEnvelope;
        if (batches == 0U) keep("traffic_batch1", buffer, length);
        std::vector<Routing_TrafficRecord> records;
        Gateway_Traffic t = Gateway_Traffic_init_zero;
        t.records.funcs.decode = collectRecord;
        t.records.arg = &records;
        pb_istream_t in = pb_istream_from_buffer(buffer, length);
        ok = ok && pb_decode(&in, Gateway_Traffic_fields, &t) && records.size() == taken &&
             t.batch_sequence == batches + 1U && t.gateway_id == kGateway && t.lost_records == g_lost &&
             t.uptime_ms == 123456789012ULL;
        all.insert(all.end(), records.begin(), records.end());
        dropLoraTrafficRecords(taken);
        ++batches;
    }
    bool order = all.size() == 48U;
    for (size_t i = 0; order && i < all.size(); ++i)
        order = all[i].sequence == 65535U - i && all[i].origin == 1022U && all[i].type == 6U &&
                all[i].age_ms == testTick - i && all[i].kind == i % 21U && all[i].reason == 7U &&
                all[i].target == 1023U;
    check(ok && order, "traffic batches carry every record in order", "batches=" + std::to_string(batches));
    check(largest <= AppConfig::kCodecBufferSize, "largest traffic envelope fits", std::to_string(largest) + " bytes");
    size_t length = 0, taken = 0;
    uint8_t buffer[AppConfig::kCodecBufferSize];
    check(!RoutingReport::encodeTrafficBatch(99U, 0U, 0U, buffer, sizeof(buffer), length, taken) && taken == 0U,
          "no batch when no records wait");
}

void testHealth(Sim::Network& net)
{
    // fillHealth reads loraRoutingEngine(), which is the gateway in this test.
    const Routing::Engine& router = net.engine(101);
    Routing_Node health = Routing_Node_init_zero;
    const bool filled = RoutingReport::fillHealth(health, net.now);
    const Routing::Stats& s = net.engine(kGateway).stats();
    check(filled && health.role == 3U && health.parent == 0U && health.neighbours == 6U &&
          health.children == 6U && health.frames_sent == s.framesSent && health.forwarded == s.forwarded,
          "gateway health matches the engine", "children=" + std::to_string(health.children));
    check(router.hasParent() && router.parentAddress() == kGateway && router.rank() == 1U,
          "router 101 sits under the gateway at rank 1");

    // STATUS with the routing block round-trips through the real schema.
    Status_Message status = Status_Message_init_zero;
    status.node_id = 12;
    status.has_routing = true;
    status.routing = health;
    status.routing.role = 2U;
    status.routing.parent = kGateway;
    status.routing.rank = 1U;
    uint8_t buffer[AppConfig::kCodecBufferSize];
    size_t length = 0;
    Status_Message back = Status_Message_init_zero;
    bool ok = encodeEncryptedMessage(Status_Message_fields, &status, buffer, sizeof(buffer), length);
    keep("status_routing", buffer, length);
    pb_istream_t in = pb_istream_from_buffer(buffer, length);
    ok = ok && pb_decode(&in, Status_Message_fields, &back) && back.has_routing && back.routing.role == 2U &&
         back.routing.parent == kGateway && back.routing.frames_sent == s.framesSent;
    check(ok, "STATUS routing block round-trips", "bytes=" + std::to_string(length));
}
} // namespace

int main(int argc, char** argv)
{
    Sim::Network net;
    net.rng.seed(2026U);
    buildTree(net);
    g_net = &net;
    net.startAll(20000U);
    net.run(20U * 60000U);
    testTopology(net);
    testTraffic();
    testHealth(net);
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--write=", 8) != 0) continue;
        // Plain protobuf (the AES envelope is not part of this check), nanopb encoder output.
        std::ofstream out(argv[i] + 8, std::ios::binary);
        out << "{\n  \"note\": \"nanopb encodings from report_test.cpp (seed 2026); decoded by the server test\",\n"
               "  \"vectors\": {\n";
        size_t n = 0;
        for (const auto& v : g_vectors)
            out << "    \"" << v.first << "\": \"" << v.second << (++n < g_vectors.size() ? "\",\n" : "\"\n");
        out << "  }\n}\n";
        std::printf("WROTE %zu vectors to %s\n", g_vectors.size(), argv[i] + 8);
    }
    std::printf("%s %d checks passed, %d failed\n", g_fail ? "FAIL" : "PASS", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
