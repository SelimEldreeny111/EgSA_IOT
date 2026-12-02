/**
 * @file scenario_test.cpp
 * @brief The ten scenarios of the seniors' wiot-v5-flow.html ("V5 + review
 *        fixes") run on the real Routing::Engine in the network simulator.
 *
 * Topology of the flow map: gateways GW1, GW2; routers R1-R4; sensors N1-N8.
 *   GW1: R1, R2        GW2: R2 (backup), R3, N8
 *   R1: N1, N2, R4 (backup)   R2: R4     R3: N3, N4     R4: N5, N6, N7
 * Run with "-v" to print the event trace of a failing scenario.
 */
#include "RoutingSim.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>

using namespace Sim;
using Routing::NeighbourState;

namespace {

enum : uint16_t { N1 = 1, N2, N3, N4, N5, N6, N7, N8, R1 = 101, R2, R3, R4, GW1 = 1001, GW2 = 1002 };

int g_pass = 0, g_fail = 0;
bool g_verbose = false;
uint32_t g_seedOffset = 0; ///< --seed=K reruns every scenario with other random draws

void check(bool ok, const std::string& name, const std::string& detail = "")
{
    std::printf("%s %s%s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.empty() ? "" : ("  [" + detail + "]").c_str());
    (ok ? g_pass : g_fail)++;
}

std::string str(uint32_t v) { return std::to_string(v); }

Routing::Config baseConfig()
{
    Routing::Config c;
    c.network = 7;
    c.beaconIntervalMs = 90000U;
    return c;
}

/** Flow map. R1-R4 and GW2-R2 start disabled so the first tree is the flow's (R4 under R2, R2 under GW1). */
void build(Network& net, uint32_t seed)
{
    net.rng.seed(seed + g_seedOffset * 7919U);
    const Routing::Config c = baseConfig();
    for (uint16_t gw : {GW1, GW2}) net.add(gw, Role::Gateway, c);
    for (uint16_t r : {R1, R2, R3, R4}) net.add(r, Role::Router, c);
    for (uint16_t n = N1; n <= N8; ++n) net.add(n, Role::Leaf, c);
    net.link(GW1, R1); net.link(GW1, R2); net.link(GW2, R3); net.link(GW2, N8);
    net.link(R1, N1); net.link(R1, N2); net.link(R2, R4); net.link(R3, N3); net.link(R3, N4);
    net.link(R4, N5); net.link(R4, N6); net.link(R4, N7);
}

/** Switch the network on, let the tree form, then enable the backup links. */
void formTree(Network& net)
{
    net.startAll(10000U);
    net.run(6U * 60000U);
    net.link(R1, R4);
    net.link(GW2, R2);
    net.run(4U * 60000U);
    net.resetCounters();
}

uint32_t latencyMs(Network& net, uint32_t id)
{
    const Record& r = net.records.at(id);
    return r.deliveries ? r.deliveredMs - r.createdMs : 0U;
}

const Routing::Neighbour* neighbourAt(Network& net, uint16_t at, uint16_t address)
{
    Routing::Engine& e = net.engine(at);
    for (size_t i = 0; i < Routing::Engine::neighbourCapacity(); ++i)
        if (e.neighbour(i).used && e.neighbour(i).address == address) return &e.neighbour(i);
    return nullptr;
}

void dumpTrace(Network& net)
{
    if (!g_verbose) return;
    for (const auto& line : net.log) std::printf("    %s\n", line.c_str());
}

// --------------------------------------------------------------- scenarios

void s01Discovery()
{
    std::printf("\n== Scenario 1: network discovery\n");
    Network net;
    build(net, 101);
    net.trace = g_verbose;
    net.startAll(10000U);
    net.run(6U * 60000U);
    bool all = true;
    for (uint16_t a : {R1, R2, R3, R4, N1, N2, N3, N4, N5, N6, N7, N8}) all = all && net.engine(a).hasParent();
    check(all, "every router and sensor has a parent within 6 minutes");
    check(net.parentOf(R1) == GW1 && net.parentOf(R2) == GW1 && net.parentOf(R3) == GW2,
          "routers R1, R2 under GW1 and R3 under GW2 (rank 1)",
          "R1->" + str(net.parentOf(R1)) + " R2->" + str(net.parentOf(R2)) + " R3->" + str(net.parentOf(R3)));
    check(net.parentOf(R4) == R2 && net.engine(R4).rank() == 2U, "R4 takes R2 as parent (rank 2)",
          "R4->" + str(net.parentOf(R4)) + " rank " + str(net.engine(R4).rank()));
    check(net.parentOf(N1) == R1 && net.parentOf(N2) == R1 && net.parentOf(N3) == R3 && net.parentOf(N4) == R3 &&
              net.parentOf(N5) == R4 && net.parentOf(N6) == R4 && net.parentOf(N7) == R4 && net.parentOf(N8) == GW2,
          "sensors pick their only parent (N1,N2->R1; N3,N4->R3; N5-N7->R4; N8->GW2)");
    check(net.countAll(EventKind::BeaconSent) > 0 && net.count(N5, EventKind::BeaconSent) == 0,
          "gateways and routers beacon; sensors never do");
    dumpTrace(net);
}

void s02Reading()
{
    std::printf("\n== Scenario 2: reading with ACKs\n");
    Network net;
    build(net, 202);
    formTree(net);
    net.trace = g_verbose;
    const uint32_t id = net.report(N5, MessageType::Status, 65);
    net.run(20000U);
    const Record& r = net.records.at(id);
    check(r.deliveries == 1, "N5's reading reaches the gateway exactly once", "deliveries " + str(r.deliveries));
    check(r.hops == 3, "it travels N5 -> R4 -> R2 -> GW1 (3 hops)", "hops " + str(r.hops));
    check(net.count(R4, EventKind::AckSent) >= 1 && net.count(R2, EventKind::AckSent) >= 1 &&
              net.count(GW1, EventKind::AckSent) >= 1,
          "every hop ACKs (R4, R2, GW1)");
    check(latencyMs(net, id) < 8000U, "end-to-end latency under 8 s (about 2 s, plus up to one retry)",
          str(latencyMs(net, id)) + " ms");
    dumpTrace(net);
}

void s03LostAck()
{
    std::printf("\n== Scenario 3: lost ACK\n");
    Network net;
    build(net, 303);
    formTree(net);
    net.trace = g_verbose;
    int dropped = 0;
    const size_t r2 = net.indexOf(R2);
    net.dropFilter = [&](size_t from, const uint8_t* f, size_t) {
        // The first ACK R2 sends back to R4 is lost on air.
        const bool ackToR4 = from == r2 && (f[0] & 0x0F) == 6 && ((f[4] << 8) | f[5]) == R4;
        if (ackToR4 && dropped == 0) { ++dropped; return true; }
        return false;
    };
    const uint32_t id = net.report(N5, MessageType::Status, 65);
    net.run(30000U);
    check(dropped == 1, "R2's ACK to R4 is lost once");
    check(net.count(R4, EventKind::Retry) >= 1, "R4 retries with the same origin and sequence");
    check(net.count(R2, EventKind::Duplicate) + net.count(GW1, EventKind::Duplicate) >= 1,
          "the copy is caught by a duplicate cache (R2 re-ACKs it, or GW1 if the retry went via R1)");
    check(net.records.at(id).deliveries == 1, "only one copy reaches the server",
          "deliveries " + str(net.records.at(id).deliveries));
    dumpTrace(net);
}

void s04WeakLink()
{
    std::printf("\n== Scenario 4: weak link\n");
    Network net;
    build(net, 404);
    formTree(net);
    net.trace = g_verbose;
    for (uint16_t peer : {GW1, GW2, R4}) net.setLoss(R2, peer, 1.0); // noise around R2
    std::vector<uint32_t> ids;
    for (int k = 0; k < 3; ++k) {
        net.run(30000U);
        ids.push_back(net.report(N6, MessageType::Status, 65));
        net.run(60000U);
    }
    net.run(30000U); // 4 minutes of noise in total
    bool all = true;
    for (uint32_t id : ids) all = all && net.records.at(id).deliveries == 1;
    check(all, "all three readings during the noise are delivered");
    check(net.count(R4, EventKind::Alternate) >= 1, "after one retry R4 tries its next neighbour, R1",
          str(net.count(R4, EventKind::Alternate)) + " alternates");
    const Routing::Neighbour* r2 = neighbourAt(net, R4, R2);
    check(r2 != nullptr && r2->state == NeighbourState::Inactive, "after 3 failed transactions R4 marks R2 inactive");
    check(net.parentOf(R4) == R1, "R4 moves to R1", "R4->" + str(net.parentOf(R4)));
    for (uint16_t peer : {GW1, GW2, R4}) net.setLoss(R2, peer, 0.0); // the noise stops
    net.run(100000U);
    r2 = neighbourAt(net, R4, R2);
    check(r2 != nullptr && r2->state == NeighbourState::Inactive,
          "one beacon after the noise is not enough: R2 stays inactive (3 of 4 needed)");
    net.run(9U * 60000U);
    r2 = neighbourAt(net, R4, R2);
    check(r2 != nullptr && r2->state == NeighbourState::Active, "after 3 of 4 beacons R2 comes back as a backup");
    check(net.parentOf(R4) == R1, "R4 keeps R1 (equal cost: no switch back and forth)");
    dumpTrace(net);
}

void s05RouterFailure()
{
    std::printf("\n== Scenario 5: router failure\n");
    Network net;
    build(net, 505);
    formTree(net);
    net.trace = g_verbose;
    net.powerOff(R2);
    const uint32_t id = net.report(N5, MessageType::Status, 65);
    net.run(30000U);
    check(net.records.at(id).deliveries == 1, "N5's reading is delivered although R2 lost power");
    check(net.count(R4, EventKind::Retry) >= 1 && net.count(R4, EventKind::Alternate) >= 1,
          "R4 retries R2 once, then sends through R1");
    std::vector<uint32_t> later;
    for (int k = 0; k < 3; ++k) {
        later.push_back(net.report(N5, MessageType::Status, 65));
        net.run(60000U);
    }
    net.run(4U * 60000U);
    const Routing::Neighbour* r2 = neighbourAt(net, R4, R2);
    check(r2 == nullptr || r2->state == NeighbourState::Inactive, "R4 drops R2 (failed transactions, missed beacons)");
    check(net.parentOf(R4) == R1, "R4 now uses R1 as parent: the network has healed",
          "R4->" + str(net.parentOf(R4)));
    bool all = true;
    for (uint32_t i : later) all = all && net.records.at(i).deliveries == 1;
    check(all, "later readings keep arriving");
    dumpTrace(net);
}

void s06GatewayFailure()
{
    std::printf("\n== Scenario 6: gateway failure\n");
    Network net;
    build(net, 606);
    formTree(net);
    net.trace = g_verbose;
    net.powerOff(GW1);
    std::vector<uint32_t> ids;
    for (int k = 0; k < 8; ++k) {
        ids.push_back(net.report(N1, MessageType::Status, 65));
        net.run(60000U);
    }
    net.run(4U * 60000U);
    check(net.parentOf(R2) == GW2, "R2 switches to GW2", "R2->" + str(net.parentOf(R2)));
    check(net.parentOf(R1) == R4 && net.engine(R1).rank() == 3U,
          "R1 has no gateway left; it takes R4 (rank 2), a longer path (rank 3)",
          "R1->" + str(net.parentOf(R1)) + " rank " + str(net.engine(R1).rank()));
    check(net.parentOf(R4) == R2, "parent-ID check: R4 never takes R1, whose parent is R4",
          "R4->" + str(net.parentOf(R4)));
    int delivered = 0;
    for (uint32_t id : ids) delivered += net.records.at(id).deliveries == 1;
    check(delivered == static_cast<int>(ids.size()), "N1's readings are buffered and all reach GW2",
          str(delivered) + "/" + str(ids.size()));
    // A loop brings one message back to a node through another neighbour; plain
    // duplicates are retransmissions whose ACK was lost (answered again, 5.4 rule 5).
    int loops = 0;
    for (auto& n : net.nodes)
        for (const auto& d : n->duplicateFrom) loops += d.second.size() > 1U;
    check(loops == 0 && net.countAll(EventKind::Duplicate) <= 10, "no forwarding loop (duplicates only from lost ACKs)",
          str(loops) + " loops, " + str(net.countAll(EventKind::Duplicate)) + " duplicates");
    dumpTrace(net);
}

void s07Command()
{
    std::printf("\n== Scenario 7: command to a node\n");
    Network net;
    build(net, 707);
    formTree(net);
    net.report(N5, MessageType::Status, 65); // the reading teaches the reverse path
    net.run(20000U);
    net.resetCounters();
    net.trace = g_verbose;
    const uint32_t start = net.now;
    const uint32_t id = net.command(GW1, N5);
    net.run(20000U);
    Node& n5 = net.node(N5);
    check(id != 0 && n5.received.size() == 1, "GW1 -> R2 -> R4 -> N5 delivers the command once",
          str(n5.received.size()) + " deliveries");
    check(!n5.received.empty() && !n5.received[0].flood, "it follows the learned reverse path (no flood)");
    check(net.countAll(EventKind::FloodSent) <= 12, "fallback floods after radio collisions stay bounded (3 copies per sender)",
          str(net.countAll(EventKind::FloodSent)) + " flood frames");
    bool replied = false;
    uint32_t rtt = 0;
    for (auto& r : net.records)
        // >= 1: if a gateway's ACK is lost the reply may also arrive through the
        // other gateway; the server stores one copy (design section 8).
        if (r.second.type == MessageType::CommandResult && r.second.origin == N5 && r.second.deliveries >= 1) {
            replied = true;
            rtt = r.second.deliveredMs - start;
        }
    check(replied, "N5's CMD_RESULT climbs back to the gateway", "round trip " + str(rtt) + " ms");
    dumpTrace(net);
}

void s08StaleAndSleeping()
{
    std::printf("\n== Scenario 8: stale route and sleeping sensor\n");
    {
        Network net;
        build(net, 808);
        formTree(net);
        net.trace = g_verbose;
        const uint32_t id = net.command(GW1, N7); // N7 never reported: no route anywhere
        net.run(30000U);
        check(id != 0 && net.node(N7).received.size() == 1, "GW1 has no route to N7: the bounded flood reaches it once",
              str(net.node(N7).received.size()) + " deliveries");
        check(net.countAll(EventKind::FloodSent) <= 12, "GW1 and the 3 routers it reaches send at most 3 copies each",
              str(net.countAll(EventKind::FloodSent)) + " flood frames");
        check(net.node(N1).received.empty() && net.node(N5).received.empty(), "only the named target acts on it");
        dumpTrace(net);
    }
    {
        Network net;
        build(net, 818);
        Node& n6 = net.node(N6);
        n6.config.sleepy = true;
        formTree(net);
        net.trace = g_verbose;
        const uint32_t first = net.report(N6, MessageType::Status, 65); // tells R4 that N6 sleeps
        for (int k = 0; k < 40 && net.records.at(first).deliveries == 0; ++k) net.run(5000U); // N6 finds R4 first
        check(net.records.at(first).deliveries == 1, "the sleeping N6 joins and reports through R4");
        const uint32_t id = net.command(GW1, N6);
        net.run(60000U);
        check(id != 0 && net.node(N6).received.empty() && net.count(R4, EventKind::MailboxHeld) == 1,
              "N6 is asleep: R4 keeps the command in N6's mailbox");
        check(net.count(R4, EventKind::TransactionFailed) == 0, "R4 does not waste retries on a sleeping radio");
        net.report(N6, MessageType::Status, 65); // N6 wakes and sends its reading
        net.run(20000U);
        check(net.node(N6).received.size() == 1 && net.count(R4, EventKind::MailboxReleased) == 1,
              "right after N6's reading, R4 sends the command inside N6's receive window");
        dumpTrace(net);
    }
}

void s09RouterReboot()
{
    std::printf("\n== Scenario 9: router reboot\n");
    Network net;
    build(net, 909);
    formTree(net);
    net.trace = g_verbose;
    // R3's own sequence numbers as delivered at either gateway (the server's view).
    auto lastOwnSequence = [&net]() {
        int last = -1;
        for (uint16_t gw : {GW1, GW2})
            for (const auto& d : net.node(gw).deliveredHere)
                if (d.first == R3) last = d.second;
        return last;
    };
    net.report(R3, MessageType::Status, 65);
    net.run(20000U);
    const int before = lastOwnSequence();
    net.powerOff(R3);
    net.run(10000U);
    net.powerOn(R3); // same EEPROM image: the counter skips past the reserved block
    net.run(5U * 60000U);
    net.report(R3, MessageType::Status, 65);
    net.run(20000U);
    const int after = lastOwnSequence();
    check(before >= 0 && after - before > 100 && after - before <= 200,
          "R3's own readings jump more than one block after the reboot (server: reboot, not 99 lost)",
          str(static_cast<uint32_t>(before)) + " -> " + str(static_cast<uint32_t>(after)));
    check(net.count(N3, EventKind::BeaconDiscarded) == 0 && net.count(GW2, EventKind::BeaconDiscarded) == 0,
          "neighbours accept R3's beacons at once (sequence jumped ahead, nothing discarded)");
    check(net.parentOf(N3) == R3 && net.parentOf(N4) == R3, "N3 and N4 stay under R3");
    const uint32_t id = net.report(N3, MessageType::Status, 65);
    net.run(20000U);
    check(net.records.at(id).deliveries == 1, "readings carry on through the rebooted router");
    dumpTrace(net);
}

void s10PowerCut()
{
    std::printf("\n== Scenario 10: power cut\n");
    Network net;
    build(net, 1010);
    net.link(R1, R4);
    net.link(GW2, R2);
    for (auto& n : net.nodes)
        if (n->role != Role::Gateway) n->statusPeriodMs = 5U * 60000U;
    net.trace = g_verbose;
    net.startAll(0U); // power returns to the whole site at the same moment
    net.run(25U * 60000U);
    bool all = true;
    std::string orphans;
    for (auto& n : net.nodes) {
        if (n->role == Role::Gateway || n->engine->hasParent()) continue;
        all = false;
        orphans += str(n->address) + "(";
        for (size_t i = 0; i < Routing::Engine::neighbourCapacity(); ++i) {
            const Routing::Neighbour& nb = n->engine->neighbour(i);
            if (nb.used)
                orphans += str(nb.address) + ":r" + str(nb.rank) + (nb.state == NeighbourState::Active ? "A" : "I") +
                           ":p" + str(nb.parent) + " ";
        }
        orphans += ") ";
    }
    check(all, "the tree forms although every node starts together (jittered beacons)", orphans);
    int sent = 0, delivered = 0;
    for (auto& r : net.records)
        if (r.second.createdMs + 120000U < net.now) { ++sent; delivered += r.second.deliveries ? 1 : 0; }
    check(sent > 0 && delivered * 100 >= sent * 95, "at least 95 % of readings delivered",
          str(delivered) + "/" + str(sent) + ", " + str(static_cast<uint32_t>(net.collisions)) + " collisions");
    dumpTrace(net);
}

void s11Downlink()
{
    std::printf("\n== Scenario 11: downlink through two gateways (phase 3)\n");
    {
        Network net;
        build(net, 1111);
        formTree(net);
        net.trace = g_verbose;
        // The server sends one broadcast through every gateway of the site (design section 8).
        const uint32_t a = net.command(GW1, Routing::kBroadcastAddress);
        const uint32_t b = net.command(GW2, Routing::kBroadcastAddress);
        net.run(90000U);
        int reached = 0, nodes = 0, repeats = 0;
        for (auto& n : net.nodes) {
            if (n->role == Role::Gateway) continue;
            ++nodes;
            int fromA = 0, fromB = 0;
            for (const auto& payload : n->receivedPayloads) {
                const uint32_t id = (static_cast<uint32_t>(payload[0]) << 24) | (static_cast<uint32_t>(payload[1]) << 16) |
                                    (static_cast<uint32_t>(payload[2]) << 8) | payload[3];
                fromA += id == a; fromB += id == b;
            }
            reached += (fromA + fromB) > 0;
            repeats += (fromA > 1) + (fromB > 1);
        }
        check(a && b && reached == nodes, "every node gets the broadcast", str(reached) + "/" + str(nodes));
        check(repeats == 0, "no node acts twice on one gateway's flood", str(repeats) + " repeats");
        check(net.countAll(EventKind::FloodSent) <= 2 * 3 * 6,
              "flood copies stay bounded (3 per gateway and router, per broadcast)",
              str(net.countAll(EventKind::FloodSent)) + " flood frames");
        auto repliesIn = [&net](int& replies) {
            int delivered = 0;
            replies = 0;
            for (auto& r : net.records)
                if (r.second.type == MessageType::CommandResult) { ++replies; delivered += r.second.deliveries ? 1 : 0; }
            return delivered;
        };
        int replies = 0;
        const int early = repliesIn(replies);
        check(replies > 0 && early * 100 >= replies * 80, "replies to the broadcast are spread, most arrive within 90 s",
              str(early) + "/" + str(replies) + ", " + str(static_cast<uint32_t>(net.collisions)) + " collisions");
        net.run(90000U);
        const int all = repliesIn(replies);
        check(all == replies, "no reply is lost: all reach the server within 3 minutes", str(all) + "/" + str(replies));
        dumpTrace(net);
    }
    {
        Network net;
        build(net, 1112);
        formTree(net);
        const uint32_t first = net.report(N5, MessageType::Status, 65); // GW1 learns N5 via R2
        net.run(20000U);
        check(net.records.at(first).deliveries >= 1, "N5's reading teaches GW1 the path through R2");
        net.trace = g_verbose;
        net.powerOff(R2);                    // the reverse route at GW1 now points at a dead router
        net.run(9U * 60000U);                // R4 moves to its backup parent R1
        const uint32_t id = net.command(GW1, N5);
        net.run(90000U);
        check(id != 0 && net.node(N5).received.size() == 1,
              "the stale route fails over: the command still reaches N5 once", str(net.node(N5).received.size()) + " deliveries");
        dumpTrace(net);
    }
    {
        Network net;
        build(net, 1113);
        formTree(net);
        net.report(N5, MessageType::Status, 65);
        net.run(20000U);
        net.resetCounters();
        net.trace = g_verbose;
        net.powerOff(N5);                    // target gone: the command must die, not circulate
        const uint32_t id = net.command(GW1, N5, 20000U);
        net.run(120000U);
        size_t queued = 0;
        for (auto& n : net.nodes)
            if (n->engine) queued += n->engine->queueDepth();
        check(id != 0 && queued == 0, "an undeliverable command leaves every queue after its lifetime",
              str(queued) + " entries left");
        check(net.countAll(EventKind::TransactionFailed) <= 6 && net.countAll(EventKind::FloodSent) <= 12,
              "and costs a bounded number of retries and flood copies",
              str(net.countAll(EventKind::TransactionFailed)) + " failed hops, " +
              str(net.countAll(EventKind::FloodSent)) + " flood frames");
        dumpTrace(net);
    }
}

/** Sleep until the node's own work is done, as the firmware's power manager does. */
void runUntilIdle(Network& net, uint16_t address, uint32_t limitMs)
{
    for (uint32_t waited = 0; waited < limitMs && net.engine(address).wantsReceiver(net.now); waited += 250U)
        net.run(250U);
}

void s12SleepingAcrossStandby()
{
    std::printf("\n== Scenario 12: sleeping sensor across Standby resets (phase 3)\n");
    {
        // The warm word itself: one RTC backup register, checked.
        int roundTrips = 0, rejected = 0, flips = 0;
        for (uint16_t parent : {0, 1, 101, 1022})
            for (uint8_t counter : {0, 1, 64, 127}) {
                Routing::WarmState in;
                in.parent = parent;
                in.parentRank = parent ? static_cast<uint8_t>(parent % 7U) : Routing::kNoRank;
                in.counterLow = counter;
                Routing::WarmState out;
                const uint32_t word = Routing::packWarmState(in);
                roundTrips += word != 0U && Routing::unpackWarmState(word, out) && out.parent == in.parent &&
                              out.parentRank == in.parentRank && out.counterLow == in.counterLow;
                for (int bit = 0; bit < 32; ++bit, ++flips)
                    rejected += !Routing::unpackWarmState(word ^ (1UL << bit), out);
            }
        Routing::WarmState out;
        check(roundTrips == 16 && !Routing::unpackWarmState(0U, out) && !Routing::unpackWarmState(600U, out),
              "warm word round-trips; an empty register or a stale duration value is rejected");
        check(rejected == flips, "every single-bit error is rejected (CRC-12)",
              str(rejected) + "/" + str(flips));
    }
    {
        Network net;
        build(net, 1212);
        Node& n6 = net.node(N6);
        n6.config.sleepy = true;
        n6.config.messageLifetimeMs = 3U * 90000U; // as the firmware sets for sleeping leaves
        formTree(net);
        const uint32_t first = net.report(N6, MessageType::Status, 65);
        for (int k = 0; k < 40 && net.records.at(first).deliveries == 0; ++k) net.run(5000U);
        // >= 1: a lost ACK can make R2 also deliver it through GW2; the server keeps one copy.
        check(net.records.at(first).deliveries >= 1 && net.parentOf(N6) == R4, "N6 joins R4 (cold start)",
              str(net.records.at(first).deliveries) + " deliveries, parent " + str(net.parentOf(N6)));
        net.trace = g_verbose;
        const uint32_t writesBefore = n6.storageWrites;
        const int wakes = 30;
        int quick = 0, restored = 0;
        uint32_t worst = 0, command = 0;
        for (int w = 0; w < wakes; ++w) {
            runUntilIdle(net, N6, 60000U);
            const uint32_t word = Routing::packWarmState(net.engine(N6).warmState());
            net.powerOff(N6);                                   // reset into Standby
            // The server sends while N6 sleeps; the lifetime outlasts the sleep (APP_ROUTING_COMMAND_LIFETIME_SECONDS).
            if (w == 10) command = net.command(GW1, N6, 1800000U);
            net.run(10U * 60000U);
            Routing::WarmState warm;
            if (Routing::unpackWarmState(word, warm)) {
                ++restored;
                net.powerOnWarm(N6, warm);
            } else {
                net.powerOn(N6);
            }
            const uint32_t start = net.now;
            const uint32_t id = net.report(N6, MessageType::Status, 65);
            for (int k = 0; k < 120 && net.records.at(id).deliveries == 0; ++k) net.run(250U);
            const Record& r = net.records.at(id);
            if (r.deliveries) {
                worst = std::max(worst, r.deliveredMs - start);
                // A beacon wait would take tens of seconds (90 s interval); a collision retry a few.
                quick += r.deliveredMs - start < 15000U;
            }
        }
        runUntilIdle(net, N6, 60000U);
        check(restored == wakes && quick == wakes, "every wake reports through the stored parent within 15 s (no beacon wait)",
              str(quick) + "/" + str(wakes) + ", worst " + str(worst) + " ms");
        check(n6.storageWrites - writesBefore <= 1U, "30 wakes cost at most one EEPROM write",
              str(n6.storageWrites - writesBefore) + " writes");
        // Reports may reach the server through either gateway (R2 also hears GW2).
        std::set<uint16_t> unique;
        for (uint16_t gw : {GW1, GW2})
            for (const auto& d : net.node(gw).deliveredHere)
                if (d.first == N6) unique.insert(d.second);
        const std::vector<uint16_t> seqs(unique.begin(), unique.end());
        int gaps = 0;
        for (size_t i = 1; i < seqs.size(); ++i) gaps += static_cast<uint16_t>(seqs[i] - seqs[i - 1]) != 1U;
        check(seqs.size() >= static_cast<size_t>(wakes) && gaps == 0,
              "N6's sequence numbers continue across resets (no reuse, no jumps)", str(gaps) + " gaps");
        check(command != 0 && net.count(R4, EventKind::MailboxHeld) >= 1 && net.node(N6).received.size() == 1,
              "a command sent while N6 slept waits in R4's mailbox and arrives after the next wake");
        dumpTrace(net);
    }
    {
        Network net;
        build(net, 1213);
        Node& n6 = net.node(N6);
        n6.config.sleepy = true;
        n6.config.messageLifetimeMs = 3U * 90000U;
        formTree(net);
        const uint32_t first = net.report(N6, MessageType::Status, 65);
        for (int k = 0; k < 40 && net.records.at(first).deliveries == 0; ++k) net.run(5000U);
        net.link(R1, N6);                                       // another router in range
        runUntilIdle(net, N6, 60000U);
        const uint32_t word = Routing::packWarmState(net.engine(N6).warmState());
        net.powerOff(N6);
        net.trace = g_verbose;
        net.powerOff(R4);                                       // its parent dies while N6 sleeps
        net.run(10U * 60000U);
        Routing::WarmState warm;
        Routing::unpackWarmState(word, warm);
        net.powerOnWarm(N6, warm);
        const uint32_t id = net.report(N6, MessageType::Status, 65);
        for (int k = 0; k < 60 && net.records.at(id).deliveries == 0; ++k) net.run(5000U);
        check(net.records.at(id).deliveries == 1 && net.parentOf(N6) == R1,
              "a stored parent that died is replaced; the reading still arrives",
              "parent " + str(net.parentOf(N6)));
        dumpTrace(net);
    }
}

} // namespace

int main(int argc, char** argv)
{
    int only = 0; // scenario number, 0 = all
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "-v") == 0) g_verbose = true;
        else if (std::strncmp(argv[i], "--seed=", 7) == 0) g_seedOffset = static_cast<uint32_t>(std::atoi(argv[i] + 7));
        else only = std::atoi(argv[i]);
    }
    void (*const scenarios[])() = {s01Discovery, s02Reading, s03LostAck, s04WeakLink, s05RouterFailure,
                                   s06GatewayFailure, s07Command, s08StaleAndSleeping, s09RouterReboot, s10PowerCut,
                                   s11Downlink, s12SleepingAcrossStandby};
    for (int i = 0; i < 12; ++i)
        if (only == 0 || only == i + 1) scenarios[i]();
    std::printf("\nSCENARIO SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
