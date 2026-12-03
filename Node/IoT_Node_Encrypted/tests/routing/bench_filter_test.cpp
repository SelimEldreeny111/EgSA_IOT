/**
 * @file bench_filter_test.cpp
 * @brief Bench neighbour filter (src/routing/BenchFilter.h): console commands,
 *        the saved EEPROM record, frame matching, and a simulated bench where
 *        three devices hear each other but the filter forces a 2-hop tree.
 */
#include "RoutingSim.h"
#include "../../src/routing/BenchFilter.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace Routing;
using Sim::Network;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& name)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name.c_str());
    (ok ? g_pass : g_fail)++;
}

std::string listOf(const BenchFilter& f)
{
    char text[64];
    f.format(text, sizeof(text));
    return text;
}

void commands()
{
    BenchFilter f;
    for (const char* line : {"", "   ", "config", "ignored 5", "ignorex", "IGN", "x ignore 5"})
        check(f.command(line) == BenchFilter::Command::NotACommand, std::string("not a command: \"") + line + "\"");
    check(f.command(nullptr) == BenchFilter::Command::NotACommand, "a null line is not a command");
    check(f.command("ignore") == BenchFilter::Command::Shown && listOf(f) == "none", "\"ignore\" shows an empty list");
    check(f.command("ignore 1 22") == BenchFilter::Command::Changed && listOf(f) == "1,22", "\"ignore 1 22\" sets the list");
    check(f.ignores(1) && f.ignores(22) && !f.ignores(2), "listed neighbours are ignored, others are not");
    check(f.command("  IGNORE 22, 1 ,5,,") == BenchFilter::Command::Changed && listOf(f) == "22,1,5",
          "case, commas and extra spaces are accepted; the list is replaced");
    check(f.command("ignore 7 7 7") == BenchFilter::Command::Changed && listOf(f) == "7", "duplicates collapse");
    check(f.command("ignore 1022 1") == BenchFilter::Command::Changed && listOf(f) == "1022,1", "1022 is a valid address");
    check(f.command("Ignore") == BenchFilter::Command::Shown && listOf(f) == "1022,1", "showing does not change the list");
    for (const char* bad : {"ignore 0", "ignore 1023", "ignore 99999", "ignore abc", "ignore 5x", "ignore 5 -3",
                            "ignore none 5", "ignore 1 2 3 4 5 6 7 8 9"}) {
        check(f.command(bad) == BenchFilter::Command::Invalid && listOf(f) == "1022,1",
              std::string("rejected, list unchanged: \"") + bad + "\"");
    }
    check(f.command("ignore 1 2 3 4 5 6 7 8") == BenchFilter::Command::Changed && f.count() == 8U, "eight entries fit");
    for (const char* clear : {"ignore none", "ignore CLEAR", "ignore off "}) {
        f.command("ignore 4");
        check(f.command(clear) == BenchFilter::Command::Changed && f.count() == 0U && listOf(f) == "none",
              std::string("\"") + clear + "\" empties the list");
    }
    char tiny[4];
    f.command("ignore 1000 1001");
    f.format(tiny, sizeof(tiny));
    check(std::strlen(tiny) < sizeof(tiny), "format never overruns a short buffer");
}

void records()
{
    BenchFilter f;
    f.command("ignore 21 1 1022");
    uint8_t record[BenchFilter::kRecordLength];
    f.toRecord(record);
    BenchFilter g;
    check(g.fromRecord(record) && listOf(g) == "21,1,1022", "the saved record loads the same list");

    BenchFilter empty;
    empty.toRecord(record);
    check(g.fromRecord(record) && g.count() == 0U, "an empty list saves and loads as empty");

    uint8_t blank[BenchFilter::kRecordLength];
    std::memset(blank, 0xFF, sizeof(blank));
    g.command("ignore 5");
    check(!g.fromRecord(blank) && g.count() == 0U, "erased EEPROM (0xFF) loads as an empty filter");
    std::memset(blank, 0x00, sizeof(blank));
    check(!g.fromRecord(blank) && g.count() == 0U, "zeroed EEPROM loads as an empty filter");

    f.toRecord(record);
    record[9] ^= 0x01U;
    check(!g.fromRecord(record) && g.count() == 0U, "a corrupted record is rejected");
    f.toRecord(record);
    record[4] = 9U;
    check(!g.fromRecord(record) && g.count() == 0U, "a record with too many entries is rejected");
}

std::vector<uint8_t> frameFrom(uint16_t source)
{
    FrameHeader h;
    h.type = MessageType::Status;
    h.network = 7;
    h.source = source;
    h.destination = 1;
    h.origin = source;
    h.finalDestination = kSinkAddress;
    h.sequence = 42;
    h.hopCount = 6;
    const uint8_t payload[4] = {1, 2, 3, 4};
    h.payloadLength = sizeof(payload);
    std::vector<uint8_t> out(kMaxFrameLength);
    out.resize(encodeFrame(h, payload, out.data(), out.size()));
    return out;
}

void frames()
{
    BenchFilter f;
    const auto from22 = frameFrom(22);
    const auto from5 = frameFrom(5);
    check(!from22.empty() && !from5.empty(), "test frames encode");
    check(!f.ignoresFrame(from22.data(), from22.size()), "an empty filter ignores nothing");
    f.command("ignore 22");
    check(f.ignoresFrame(from22.data(), from22.size()), "a frame whose immediate sender is listed is ignored");
    check(!f.ignoresFrame(from5.data(), from5.size()), "a frame from another neighbour passes");
    const uint8_t garbage[3] = {0xFF, 0x00, 0x12};
    check(!f.ignoresFrame(garbage, sizeof(garbage)), "an undecodable frame is left to the engine");
}

/** All three devices hear each other; the filter cuts GW1<->S11 on both ends (bench plan 1.1). */
void simulatedBench()
{
    enum : uint16_t { GW = 1, R = 21, S = 11 };
    for (int pass = 0; pass < 2; ++pass) {
        const bool filtered = pass == 1;
        Network net;
        net.rng.seed(77);
        Config c;
        c.network = 7;
        net.add(GW, Role::Gateway, c);
        net.add(R, Role::Router, c);
        net.add(S, Role::Leaf, c);
        net.link(GW, R);
        net.link(R, S);
        net.link(GW, S); // one table: everyone hears everyone
        BenchFilter gwFilter, sensorFilter;
        gwFilter.command("ignore 11");
        sensorFilter.command("ignore 1");
        if (filtered) {
            net.receiveFilter = [&](size_t to, const uint8_t* frame, size_t length) {
                const uint16_t address = net.nodes[to]->address;
                if (address == GW) return gwFilter.ignoresFrame(frame, length);
                if (address == S) return sensorFilter.ignoresFrame(frame, length);
                return false;
            };
        }
        net.startAll(5000U);
        net.run(6U * 60000U);
        const uint32_t id = net.report(S, MessageType::Status, 65);
        net.run(30000U);
        const bool delivered = id != 0U && net.records.at(id).deliveries == 1;
        if (!filtered) {
            check(net.parentOf(S) == GW && delivered, "without the filter the sensor picks the gateway (1 hop)");
        } else {
            check(net.parentOf(S) == R && net.engine(S).rank() == 2U, "with the filter the sensor's parent is the router (rank 2)");
            int viaRouter = 0;
            for (const auto& d : net.node(GW).deliveredHere) viaRouter += d.first == S;
            check(delivered && viaRouter >= 1, "the sensor's reading reaches the gateway through the router");
        }
    }
}

} // namespace

int main()
{
    commands();
    records();
    frames();
    simulatedBench();
    std::printf("BENCH FILTER SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
