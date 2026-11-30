/**
 * @file scale_report.cpp
 * @brief Delivery ratio, latency and channel load of the routing core on random
 *        networks sized like design decision D13 (bench, pilot, design limit,
 *        two gateways) plus one deliberately overloaded case.
 *
 * Topology: gateway(s) in the middle, routers on rings, sensors spread over the
 * area; a link exists within radio range R with a loss growing towards the edge
 * of range. Every sensor and router reports Status (65 B) every P minutes and
 * full telemetry (481 B, 3 fragments) every hour. Ten minutes of warm-up let the
 * tree form before measuring. The airtime model is the planning model of design
 * section 6.2 and must be replaced by bench measurements.
 *
 * Usage: scale_report [--quick] [--markdown]
 */
#include "RoutingSim.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <cstdio>
#include <cstring>
#include <queue>
#include <string>
#include <vector>

using namespace Sim;

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Profile {
    const char* name;
    int gateways;
    int routers;
    int sensors;
    int routerDepth;        ///< deepest router (sensors add one hop)
    double sensorRadius;    ///< in units of the radio range
    uint32_t statusMinutes;
    uint32_t dataMinutes;   ///< 0 = no full telemetry
    size_t dataBytes;       ///< 177 = typical telemetry (1 frame), 481 = largest (3 frames)
    uint32_t airKbps10;     ///< air data rate x10: 24 = 2.4 kbps (deployed), 48 = 4.8 kbps
    uint32_t measureMinutes;
};

struct Result {
    double statusRatio = 0, dataRatio = 0, p50 = 0, p95 = 0, p99 = 0, max = 0, hops = 0;
    double utilisation = 0, retriesPerMessage = 0;
    uint64_t collisions = 0, sent = 0, refused = 0;
    int maxDepth = 0, orphans = 0, queuePeak = 0;
};

double distance(const Node& a, const Node& b) { return std::hypot(a.x - b.x, a.y - b.y); }

/** Hop distance from every node to the nearest gateway over the link graph (-1 = unreachable). */
std::vector<int> depths(Network& net)
{
    std::vector<int> depth(net.nodes.size(), -1);
    std::queue<size_t> todo;
    for (size_t i = 0; i < net.nodes.size(); ++i)
        if (net.nodes[i]->role == Role::Gateway) { depth[i] = 0; todo.push(i); }
    while (!todo.empty()) {
        const size_t i = todo.front();
        todo.pop();
        if (i != SIZE_MAX && depth[i] > 0 && net.nodes[i]->role == Role::Leaf) continue; // leaves never relay
        for (size_t j = 0; j < net.nodes.size(); ++j)
            if (depth[j] < 0 && net.linked(i, j)) { depth[j] = depth[i] + 1; todo.push(j); }
    }
    return depth;
}

void buildRandom(Network& net, const Profile& p, uint32_t seed)
{
    net.rng.seed(seed);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    Routing::Config c;
    c.network = 9;
    // Planning airtime model (design 6.2) scaled with the air data rate.
    c.airtimePerByteUs = 3400U * 24U / p.airKbps10;
    c.airtimeBaseMs = 100U * 24U / p.airKbps10;
    const double spacing = 2.0 * p.sensorRadius + 1.0; // gateway areas side by side
    uint16_t nextRouter = 501, nextSensor = 1;
    for (int g = 0; g < p.gateways; ++g) {
        const double gx = g * spacing, gy = 0.0;
        const size_t gi = net.add(static_cast<uint16_t>(1001 + g), Role::Gateway, c);
        net.nodes[gi]->x = gx;
        net.nodes[gi]->y = gy;
        // Routers grow the tree outward: each is placed 0.6-0.9 range from an
        // existing router or the gateway, never deeper than routerDepth.
        std::vector<std::pair<size_t, int>> anchors{{gi, 0}};
        const int routersHere = p.routers / p.gateways;
        for (int r = 0; r < routersHere; ++r) {
            for (int attempt = 0; attempt < 1000; ++attempt) {
                const auto& anchor = anchors[net.rng() % anchors.size()];
                if (anchor.second >= p.routerDepth) continue;
                const double angle = 2.0 * kPi * unit(net.rng);
                const double reach = 0.6 + 0.3 * unit(net.rng);
                const double x = net.nodes[anchor.first]->x + reach * std::cos(angle);
                const double y = net.nodes[anchor.first]->y + reach * std::sin(angle);
                if (std::hypot(x - gx, y - gy) > p.sensorRadius) continue;
                const size_t ri = net.add(nextRouter++, Role::Router, c);
                net.nodes[ri]->x = x;
                net.nodes[ri]->y = y;
                anchors.push_back({ri, anchor.second + 1});
                break;
            }
        }
        // Sensors anywhere in the area that a router or the gateway can hear.
        const int sensorsHere = p.sensors / p.gateways;
        for (int s = 0; s < sensorsHere; ++s) {
            for (int attempt = 0; attempt < 5000; ++attempt) {
                const double radius = p.sensorRadius * std::sqrt(unit(net.rng));
                const double angle = 2.0 * kPi * unit(net.rng);
                const double x = gx + radius * std::cos(angle), y = gy + radius * std::sin(angle);
                bool heard = false;
                for (const auto& a : anchors)
                    heard = heard || std::hypot(x - net.nodes[a.first]->x, y - net.nodes[a.first]->y) <= 0.9;
                if (!heard) continue;
                const size_t si = net.add(nextSensor++, Role::Leaf, c);
                net.nodes[si]->x = x;
                net.nodes[si]->y = y;
                break;
            }
        }
    }
    for (size_t i = 0; i < net.nodes.size(); ++i)
        for (size_t j = i + 1; j < net.nodes.size(); ++j) {
            const double d = distance(*net.nodes[i], *net.nodes[j]);
            if (d <= 1.0) {
                const uint16_t a = net.nodes[i]->address, b = net.nodes[j]->address;
                net.link(a, b, 0.02 + 0.15 * std::pow(d, 6.0)); // weaker towards the edge of range
            }
        }
    for (auto& n : net.nodes) {
        if (n->role == Role::Gateway) continue;
        n->statusPeriodMs = p.statusMinutes * 60000U;
        n->dataPeriodMs = p.dataMinutes * 60000U;
        n->dataBytes = p.dataBytes;
    }
}

double percentile(std::vector<uint32_t>& v, double q)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t k = std::min(v.size() - 1, static_cast<size_t>(q * (v.size() - 1) + 0.5));
    return v[k] / 1000.0;
}

Result run(const Profile& p, uint32_t seed)
{
    Network net;
    // Retry placement until every sensor can reach a gateway.
    for (uint32_t attempt = 0;; ++attempt) {
        net.nodes.clear();
        net.links.clear();
        buildRandom(net, p, seed + attempt * 1000003U);
        const std::vector<int> d = depths(net);
        if (std::all_of(d.begin(), d.end(), [](int v) { return v >= 0; })) break;
        if (attempt > 200) break;
    }
    Result res;
    for (int v : depths(net)) res.maxDepth = std::max(res.maxDepth, v);
    net.startAll(60000U);
    net.run(10U * 60000U);
    const uint32_t start = net.now;
    net.resetCounters();
    uint64_t retriesBefore = 0;
    for (auto& n : net.nodes) retriesBefore += n->engine->stats().retries;
    net.run(p.measureMinutes * 60000U);
    net.run(10U * 60000U); // drain: reports of the measured window may still be in flight
    std::vector<uint32_t> latencies;
    uint64_t status = 0, statusOk = 0, data = 0, dataOk = 0, hops = 0;
    for (auto& r : net.records) {
        const Record& rec = r.second;
        if (rec.createdMs < start || rec.createdMs >= start + p.measureMinutes * 60000U) continue;
        if (rec.type == MessageType::Status) { ++status; statusOk += rec.deliveries ? 1 : 0; }
        else if (rec.type == MessageType::Data) { ++data; dataOk += rec.deliveries ? 1 : 0; }
        else continue;
        if (rec.deliveries) { latencies.push_back(rec.deliveredMs - rec.createdMs); hops += rec.hops; }
    }
    uint64_t retries = 0;
    for (auto& n : net.nodes) {
        retries += n->engine->stats().retries;
        res.queuePeak = std::max<int>(res.queuePeak, n->engine->stats().queuePeak);
        if (n->role != Role::Gateway && !n->engine->hasParent()) ++res.orphans;
    }
    if (std::getenv("SCALE_DEBUG")) {
        std::map<uint16_t, std::pair<int, int>> perNode;
        for (auto& r : net.records) {
            const Record& rec = r.second;
            if (rec.type != MessageType::Status || rec.createdMs < start) continue;
            auto& c = perNode[rec.origin];
            ++c.first;
            c.second += rec.deliveries ? 1 : 0;
        }
        for (auto& kv : perNode) {
            if (kv.second.second == kv.second.first) continue;
            Node& n = net.node(kv.first);
            std::printf("    node %u: %d/%d delivered, parent %u rank %u neighbours %zu queue %zu\n", kv.first,
                        kv.second.second, kv.second.first, n.engine->parentAddress(), n.engine->rank(),
                        n.engine->neighbourCount(), n.engine->queueDepth());
        }
        std::printf("    orphans %d, refused %llu\n", res.orphans, static_cast<unsigned long long>(net.refusedReports));
        Routing::Stats sum;
        for (auto& n : net.nodes) {
            const Routing::Stats& s = n->engine->stats();
            sum.framesSent += s.framesSent; sum.acksSent += s.acksSent; sum.retries += s.retries;
            sum.alternates += s.alternates; sum.transactionFailures += s.transactionFailures;
            sum.duplicates += s.duplicates; sum.dropQueueFull += s.dropQueueFull; sum.dropNoRoute += s.dropNoRoute;
            sum.dropExpired += s.dropExpired; sum.dropHopLimit += s.dropHopLimit; sum.parentChanges += s.parentChanges;
            sum.beaconsSent += s.beaconsSent; sum.forwarded += s.forwarded; sum.delivered += s.delivered;
            sum.inactiveByFailures += s.inactiveByFailures; sum.inactiveBySilence += s.inactiveBySilence;
            sum.parentLost += s.parentLost; sum.parentSwitches += s.parentSwitches;
        }
        std::printf("    frames %u (acks %u, beacons %u), retries %u, alternates %u, failed transactions %u, duplicates %u\n",
                    sum.framesSent, sum.acksSent, sum.beaconsSent, sum.retries, sum.alternates, sum.transactionFailures,
                    sum.duplicates);
        std::printf("    drops: queue full %u, no route %u, expired %u, hop limit %u; parent changes %u; forwarded %u\n",
                    sum.dropQueueFull, sum.dropNoRoute, sum.dropExpired, sum.dropHopLimit, sum.parentChanges, sum.forwarded);
        std::printf("    causes: inactive by failures %u, by silence %u; parent lost %u, switched to better %u\n",
                    sum.inactiveByFailures, sum.inactiveBySilence, sum.parentLost, sum.parentSwitches);
        std::printf("    channel: collisions %llu, half-duplex %llu, link loss %llu, asleep %llu, frames on air %llu\n",
                    static_cast<unsigned long long>(net.collisions), static_cast<unsigned long long>(net.halfDuplexLosses),
                    static_cast<unsigned long long>(net.randomLosses), static_cast<unsigned long long>(net.sleepingLosses),
                    static_cast<unsigned long long>(net.framesOnAir));
    }
    res.statusRatio = status ? 100.0 * statusOk / status : 0;
    res.dataRatio = data ? 100.0 * dataOk / data : 100.0;
    res.p50 = percentile(latencies, 0.50);
    res.p95 = percentile(latencies, 0.95);
    res.p99 = percentile(latencies, 0.99);
    res.max = latencies.empty() ? 0 : percentile(latencies, 1.0);
    res.hops = latencies.empty() ? 0 : static_cast<double>(hops) / latencies.size();
    res.utilisation = 100.0 * net.airtimeMs / static_cast<double>(net.now - start) / std::max(1, p.gateways);
    res.collisions = net.collisions;
    res.sent = status + data;
    res.refused = net.refusedReports;
    res.retriesPerMessage = res.sent ? static_cast<double>(retries - retriesBefore) / res.sent : 0;
    return res;
}

} // namespace

int main(int argc, char** argv)
{
    bool quick = false, markdown = false;
    const char* only = nullptr; // --only=<text>: run the profiles whose name contains it
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--quick") == 0) quick = true;
        if (std::strcmp(argv[i], "--markdown") == 0) markdown = true;
        if (std::strncmp(argv[i], "--only=", 7) == 0) only = argv[i] + 7;
    }
    const uint32_t hour = quick ? 60U : 120U;
    const Profile profiles[] = {
        {"Bench demo: 1 GW, 1 router, 3 sensors, Status 1 min", 1, 1, 3, 1, 1.4, 1, 0, 177, 24, quick ? 30U : 60U},
        {"Pilot (D13): 1 GW, 8 routers, 50 sensors, 3 hops, Status 10 min + hourly telemetry", 1, 8, 50, 2, 2.2, 10, 60, 177, 24, hour},
        {"Pilot, every telemetry at the largest size (3 frames)", 1, 8, 50, 2, 2.2, 10, 60, 481, 24, hour},
        {"Design limit (D13): 1 GW, 15 routers, 100 sensors, 4 hops, Status 15 min + hourly telemetry", 1, 15, 100, 3, 3.0, 15, 60, 177, 24, hour},
        {"Design limit at 4.8 kbps air rate", 1, 15, 100, 3, 3.0, 15, 60, 177, 48, hour},
        {"Design limit with Status every 30 min (2.4 kbps)", 1, 15, 100, 3, 3.0, 30, 60, 177, 24, hour},
        {"Two gateways: 2 GW, 30 routers, 200 sensors, 4 hops, Status 15 min + hourly telemetry", 2, 30, 200, 3, 3.0, 15, 60, 177, 24, hour},
        {"Overload example: pilot network with Status every 1 min", 1, 8, 50, 2, 2.2, 1, 0, 177, 24, quick ? 30U : 60U},
    };
    const uint32_t seeds[] = {11, 22, 33};
    const int seedCount = quick ? 1 : 3;
    if (markdown) {
        std::printf("| Network | Max depth | Status delivered | Data delivered | Latency p50 / p95 / max (s) | Avg hops | Retries per message | Channel use | Queue peak |\n");
        std::printf("|---|---:|---:|---:|---|---:|---:|---:|---:|\n");
    }
    int failures = 0;
    for (const Profile& p : profiles) {
        if (only != nullptr && std::strstr(p.name, only) == nullptr) continue;
        Result total;
        std::vector<Result> all;
        for (int s = 0; s < seedCount; ++s) all.push_back(run(p, seeds[s]));
        // Report the worst seed for ratios and latency, the mean for load.
        Result worst = all[0];
        double util = 0, retries = 0, hops = 0;
        for (const Result& r : all) {
            worst.statusRatio = std::min(worst.statusRatio, r.statusRatio);
            worst.dataRatio = std::min(worst.dataRatio, r.dataRatio);
            worst.p50 = std::max(worst.p50, r.p50);
            worst.p95 = std::max(worst.p95, r.p95);
            worst.max = std::max(worst.max, r.max);
            worst.maxDepth = std::max(worst.maxDepth, r.maxDepth);
            worst.queuePeak = std::max(worst.queuePeak, r.queuePeak);
            util += r.utilisation / all.size();
            retries += r.retriesPerMessage / all.size();
            hops += r.hops / all.size();
        }
        const bool overload = std::strstr(p.name, "Overload") != nullptr;
        if (!overload && (worst.statusRatio < 99.0 || worst.dataRatio < 97.0)) ++failures;
        if (markdown) {
            std::printf("| %s | %d | %.1f %% | %s | %.1f / %.1f / %.1f | %.1f | %.2f | %.0f %% | %d |\n", p.name,
                        worst.maxDepth, worst.statusRatio, p.dataMinutes ? (std::to_string(worst.dataRatio).substr(0, 5) + " %").c_str() : "–",
                        worst.p50, worst.p95, worst.max, hops, retries, util, worst.queuePeak);
        } else {
            std::printf("%s\n  depth %d, Status %.1f %%, Data %.1f %%, latency p50 %.1f s p95 %.1f s max %.1f s, hops %.1f, "
                        "retries/msg %.2f, channel use %.0f %%, queue peak %d\n",
                        p.name, worst.maxDepth, worst.statusRatio, worst.dataRatio, worst.p50, worst.p95, worst.max, hops,
                        retries, util, worst.queuePeak);
        }
    }
    std::printf("%sSCALE SUMMARY: %d profile(s) below 99 %% Status / 97 %% data delivery\n", markdown ? "\n" : "", failures);
    return failures == 0 ? 0 : 1;
}
