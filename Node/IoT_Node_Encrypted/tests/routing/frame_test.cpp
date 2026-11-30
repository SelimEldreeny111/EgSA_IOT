/**
 * @file frame_test.cpp
 * @brief Routed frame codec (RoutingFrame) unit tests and the golden vectors
 *        shared with the server's Python codec.
 *
 * Usage: frame_test [--write golden_vectors.json]   (default: check only)
 * The vectors file is committed; the server test decodes and re-encodes every
 * vector with routing_protocol.py and must produce identical bytes.
 */
#include "../../src/routing/RoutingFrame.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace Routing;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& name)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name.c_str());
    (ok ? g_pass : g_fail)++;
}

std::string hex(const uint8_t* data, size_t length)
{
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < length; ++i) {
        out += digits[data[i] >> 4];
        out += digits[data[i] & 0x0F];
    }
    return out;
}

struct Vector {
    const char* name;
    FrameHeader header;
    std::vector<uint8_t> payload;
};

std::vector<uint8_t> pattern(size_t n, uint8_t seed)
{
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 29U);
    return v;
}

FrameHeader header(MessageType type, uint16_t src, uint16_t dst, uint16_t origin, uint16_t final, uint16_t seq,
                   uint8_t hops, uint8_t secVersion, uint8_t secFlags)
{
    FrameHeader h;
    h.type = type;
    h.network = 7;
    h.source = src;
    h.destination = dst;
    h.origin = origin;
    h.finalDestination = final;
    h.sequence = seq;
    h.hopCount = hops;
    h.securityVersion = secVersion;
    h.securityFlags = secFlags;
    return h;
}

std::vector<Vector> vectors()
{
    std::vector<Vector> v;
    {   // Status from N5 relayed by R4 towards R2 (hop budget already decremented)
        Vector x{"status_relayed", header(MessageType::Status, 104, 102, 5, kSinkAddress, 113, 5, 1, SecurityFlag::kEncrypted),
                 pattern(65, 1)};
        v.push_back(x);
    }
    {   // Sleeping leaf's own DATA
        Vector x{"data_sleepy_origin", header(MessageType::Data, 6, 104, 6, kSinkAddress, 0xFFFE, 6, 1, SecurityFlag::kEncrypted),
                 pattern(177, 2)};
        x.header.sleepyOrigin = true;
        v.push_back(x);
    }
    {   // Largest single frame (223 payload bytes, 240 on air)
        Vector x{"data_full_frame", header(MessageType::Data, 1, 101, 1, kSinkAddress, 7, 6, 1, SecurityFlag::kEncrypted),
                 pattern(kMaxPayloadLength, 3)};
        v.push_back(x);
    }
    {   // Second fragment of three
        std::vector<uint8_t> p = pattern(kMaxPayloadLength, 4);
        p[0] = 1;
        p[1] = 3;
        Vector x{"data_fragment_2_of_3", header(MessageType::Data, 104, 102, 5, kSinkAddress, 200, 4, 1, SecurityFlag::kEncrypted), p};
        x.header.fragmented = true;
        v.push_back(x);
    }
    {   // Command with lifetime prefix (600 s) toward N5
        std::vector<uint8_t> p = pattern(51, 5);
        p[0] = 0x02;
        p[1] = 0x58;
        Vector x{"command_unicast", header(MessageType::Command, 1001, 102, 1001, 5, 42, 6, 1, SecurityFlag::kEncrypted), p};
        v.push_back(x);
    }
    {   // Bounded flood copy of a command for N7
        std::vector<uint8_t> p = pattern(51, 6);
        p[0] = 0x00;
        p[1] = 0x3C;
        Vector x{"command_flood", header(MessageType::Command, 102, kBroadcastAddress, 1001, 7, 43, 5, 1, SecurityFlag::kEncrypted), p};
        x.header.flood = true;
        v.push_back(x);
    }
    {   // Command result climbing back
        Vector x{"command_result", header(MessageType::CommandResult, 5, 104, 5, kSinkAddress, 114, 6, 1, SecurityFlag::kEncrypted),
                 pattern(65, 7)};
        v.push_back(x);
    }
    {   // Gateway beacon: gateway 1001, rank 0, parent 0, flags utc+accepting, UTC, 3 children
        const uint8_t body[] = {0x03, 0xE9, 0x00, 0x00, 0x00, 0x03, 0x69, 0x2B, 0x5A, 0x00, 0x03};
        Vector x{"beacon_gateway", header(MessageType::Beacon, 1001, kBroadcastAddress, 1001, kBroadcastAddress, 900, 0, 0, 0),
                 std::vector<uint8_t>(body, body + sizeof(body))};
        v.push_back(x);
    }
    {   // Router withdrawal beacon (rank 0xFF)
        const uint8_t body[] = {0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        Vector x{"beacon_withdrawal", header(MessageType::Beacon, 102, kBroadcastAddress, 102, kBroadcastAddress, 17, 0, 0, 0),
                 std::vector<uint8_t>(body, body + sizeof(body))};
        v.push_back(x);
    }
    {   // ACK accepted
        Vector x{"ack_accepted", header(MessageType::Ack, 102, 104, 5, 104, 113, 0, 0, 0), std::vector<uint8_t>{0}};
        v.push_back(x);
    }
    {   // ACK duplicate for fragment 1
        Vector x{"ack_duplicate_fragment", header(MessageType::Ack, 102, 104, 5, 104, 200, 0, 0, 0), std::vector<uint8_t>{1, 1}};
        v.push_back(x);
    }
    {   // Authenticated frame with a 4-byte tag (later phase)
        Vector x{"status_with_tag", header(MessageType::Status, 3, 103, 3, kSinkAddress, 9, 6, 1,
                                           SecurityFlag::kEncrypted | SecurityFlag::kAuthenticated),
                 pattern(33, 8)};
        x.header.tag[0] = 0xDE; x.header.tag[1] = 0xAD; x.header.tag[2] = 0xBE; x.header.tag[3] = 0xEF;
        v.push_back(x);
    }
    return v;
}

bool sameHeader(const FrameHeader& a, const FrameHeader& b)
{
    return a.type == b.type && a.network == b.network && a.source == b.source && a.destination == b.destination &&
           a.origin == b.origin && a.finalDestination == b.finalDestination && a.sequence == b.sequence &&
           a.hopCount == b.hopCount && a.fragmented == b.fragmented && a.flood == b.flood &&
           a.sleepyOrigin == b.sleepyOrigin && a.payloadLength == b.payloadLength &&
           a.securityVersion == b.securityVersion && a.securityFlags == b.securityFlags &&
           std::memcmp(a.tag, b.tag, sizeof(a.tag)) == 0;
}

} // namespace

int main(int argc, char** argv)
{
    const char* writePath = (argc == 3 && std::strcmp(argv[1], "--write") == 0) ? argv[2] : nullptr;

    // CRC-8 (poly 0x07, init 0): standard check value of "123456789" is 0xF4.
    check(crc8(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xF4, "CRC-8 check value 0xF4");
    check(kMaxPayloadLength == 223 && kMaxFragmentData == 221 && kMaxFragments == 3,
          "frame budget: 223 payload bytes per 240-byte frame, 3 fragments for 640 bytes");

    std::vector<Vector> list = vectors();
    std::string json = "{\n  \"protocol_version\": 5,\n  \"vectors\": [\n";
    bool allRoundTrip = true;
    for (size_t i = 0; i < list.size(); ++i) {
        Vector& v = list[i];
        v.header.payloadLength = static_cast<uint8_t>(v.payload.size());
        uint8_t frame[kMaxFrameLength];
        const size_t length = encodeFrame(v.header, v.payload.data(), frame, sizeof frame);
        FrameHeader back;
        const uint8_t* payload = nullptr;
        size_t consumed = 0;
        const bool ok = length != 0 && length == wireLength(v.header) &&
                        decodeFrame(frame, length, back, payload, consumed) == DecodeStatus::Ok && consumed == length &&
                        sameHeader(back, v.header) && std::memcmp(payload, v.payload.data(), v.payload.size()) == 0;
        allRoundTrip = allRoundTrip && ok;
        if (!ok) std::printf("  round trip failed: %s\n", v.name);
        const FrameHeader& h = v.header;
        char fields[512];
        std::snprintf(fields, sizeof fields,
                      "    {\"name\": \"%s\", \"type\": %u, \"network\": %u, \"source\": %u, \"destination\": %u, "
                      "\"origin\": %u, \"final_destination\": %u, \"sequence\": %u, \"hop_count\": %u, "
                      "\"fragmented\": %s, \"flood\": %s, \"sleepy_origin\": %s, \"security_version\": %u, "
                      "\"security_flags\": %u, ",
                      v.name, static_cast<unsigned>(h.type), h.network, h.source, h.destination, h.origin,
                      h.finalDestination, h.sequence, h.hopCount, h.fragmented ? "true" : "false",
                      h.flood ? "true" : "false", h.sleepyOrigin ? "true" : "false", h.securityVersion,
                      h.securityFlags);
        json += fields;
        json += "\"tag\": \"" + ((h.securityFlags & SecurityFlag::kAuthenticated) ? hex(h.tag, 4) : std::string()) + "\", ";
        json += "\"payload\": \"" + hex(v.payload.data(), v.payload.size()) + "\", ";
        json += "\"frame\": \"" + hex(frame, length) + "\"}";
        json += i + 1 < list.size() ? ",\n" : "\n";
    }
    json += "  ]\n}\n";
    check(allRoundTrip, "every golden vector encodes and decodes back unchanged (" + std::to_string(list.size()) + " vectors)");

    // Rejections: each case must be Invalid, never accepted.
    {
        Vector v = list[0];
        uint8_t frame[kMaxFrameLength];
        const size_t length = encodeFrame(v.header, v.payload.data(), frame, sizeof frame);
        FrameHeader h;
        const uint8_t* p = nullptr;
        size_t c = 0;
        auto rejects = [&](void (*mutate)(uint8_t*), const char* name) {
            uint8_t copy[kMaxFrameLength];
            std::memcpy(copy, frame, length);
            mutate(copy);
            check(decodeFrame(copy, length, h, p, c) == DecodeStatus::Invalid, std::string("rejects ") + name);
        };
        rejects([](uint8_t* f) { f[0] = static_cast<uint8_t>(0x40 | (f[0] & 0x0F)); }, "another protocol version");
        rejects([](uint8_t* f) { f[0] = static_cast<uint8_t>(0x50 | 0x0F); }, "an unknown message type");
        rejects([](uint8_t* f) { f[2] |= 0x04; }, "an 11-bit source address");
        rejects([](uint8_t* f) { f[8] |= 0x80; }, "an 11-bit final destination");
        rejects([](uint8_t* f) { f[12] |= 0x40; }, "reserved header bits");
        rejects([](uint8_t* f) { f[13] = 224; }, "a payload longer than 223 bytes");
        rejects([](uint8_t* f) { f[15] = 0x80; }, "reserved security flags");
        rejects([](uint8_t* f) { f[20] ^= 0x01; }, "a corrupted payload byte (CRC)");
        FrameHeader ack = list[9].header;
        ack.securityVersion = 1;
        check(encodeFrame(ack, list[9].payload.data(), frame, sizeof frame) == 0, "refuses to encode an encrypted ACK");
        FrameHeader big = list[0].header;
        big.payloadLength = 224;
        check(encodeFrame(big, list[2].payload.data(), frame, sizeof frame) == 0, "refuses a frame over 240 bytes");
        FrameHeader badFrag = list[3].header;
        std::vector<uint8_t> fp = list[3].payload;
        fp[0] = 3; // index 3 of count 3
        badFrag.payloadLength = static_cast<uint8_t>(fp.size());
        const size_t n = encodeFrame(badFrag, fp.data(), frame, sizeof frame);
        check(n != 0 && decodeFrame(frame, n, h, p, c) == DecodeStatus::Invalid, "rejects fragment index >= count");
    }

    // Stream parser: garbage, two frames back to back, a split frame and a stale partial frame.
    {
        std::vector<uint8_t> stream = {0x00, 0x57, 0xFF, 0x55, 0x12};
        uint8_t a[kMaxFrameLength], b[kMaxFrameLength];
        list[0].header.payloadLength = static_cast<uint8_t>(list[0].payload.size());
        list[7].header.payloadLength = static_cast<uint8_t>(list[7].payload.size());
        const size_t la = encodeFrame(list[0].header, list[0].payload.data(), a, sizeof a);
        const size_t lb = encodeFrame(list[7].header, list[7].payload.data(), b, sizeof b);
        stream.insert(stream.end(), a, a + la);
        stream.insert(stream.end(), b, b + lb);
        stream.push_back(0x5A);
        FrameParser parser;
        int frames = 0;
        bool firstOk = false, secondOk = false;
        uint32_t t = 0;
        for (uint8_t byte : stream) {
            if (parser.push(byte, t++)) {
                ++frames;
                if (frames == 1) firstOk = parser.frameLength() == la && std::memcmp(parser.frame(), a, la) == 0;
                if (frames == 2) secondOk = parser.frameLength() == lb && std::memcmp(parser.frame(), b, lb) == 0;
            }
        }
        check(frames == 2 && firstOk && secondOk, "parser finds both frames between garbage bytes");
        FrameParser stale(2000);
        for (size_t i = 0; i < 20; ++i) stale.push(a[i], 0);
        bool got = false;
        for (size_t i = 0; i < la; ++i) got = stale.push(a[i], 5000) || got; // a full frame after a 5 s gap
        check(got && stale.frameLength() == la, "a stale partial frame is dropped and the next frame is still found");
    }

    if (writePath) {
        FILE* f = std::fopen(writePath, "wb");
        if (f) { std::fputs(json.c_str(), f); std::fclose(f); }
        check(f != nullptr, std::string("wrote ") + writePath);
    } else {
        // Compare with the committed vectors file when it sits next to the test.
        FILE* f = std::fopen("tests/routing/golden_vectors.json", "rb");
        if (f) {
            std::string existing;
            char buffer[4096];
            size_t n;
            while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0) existing.append(buffer, n);
            std::fclose(f);
            check(existing == json, "golden_vectors.json matches the codec");
        }
    }
    std::printf("FRAME SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
