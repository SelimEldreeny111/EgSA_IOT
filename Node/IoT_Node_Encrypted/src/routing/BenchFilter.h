/**
 * @file BenchFilter.h
 * @brief Bench-only neighbour filter: the device ignores every frame whose
 * immediate sender is listed, as if that neighbour were out of radio range.
 *
 * 1 W modules on one table all hear each other, so a bench cannot form a
 * multi-hop tree by distance (bench test plan 1.1). With this filter every
 * board runs the same bench image and the topology is set per board from the
 * debug console ("ignore 1 22"), saved across resets. The radio still receives
 * the bytes (listen-before-talk still defers to them); only the routing engine
 * never sees the frame. Set it on both ends for a symmetric cut; on one end only
 * it makes an asymmetric link.
 *
 * Compiled into the firmware only with APP_ROUTING_BENCH_TOOLS. Portable C++14,
 * host-tested in tests/routing/bench_filter_test.cpp.
 */
#ifndef WIOT_ROUTING_BENCH_FILTER_H
#define WIOT_ROUTING_BENCH_FILTER_H

#include "RoutingFrame.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace Routing {

class BenchFilter {
public:
    static constexpr size_t kMaxEntries = 8U;
    static constexpr size_t kRecordLength = 28U; ///< magic 4, count 1, reserved 3, entries 16, checksum 4
    static constexpr uint32_t kMagic = 0x31465742UL; ///< "BWF1"

    enum class Command : uint8_t {
        NotACommand, ///< the line is not an "ignore" command
        Shown,       ///< "ignore": nothing changed
        Changed,     ///< the list was replaced or cleared
        Invalid      ///< an "ignore" command with a bad argument: nothing changed
    };

    bool ignores(uint16_t source) const
    {
        for (size_t i = 0; i < count_; ++i)
            if (entries_[i] == source) return true;
        return false;
    }

    /** @brief True when @p frame (a complete frame from FrameParser) came from a listed neighbour. */
    bool ignoresFrame(const uint8_t* frame, size_t length) const
    {
        if (count_ == 0U) return false;
        FrameHeader header;
        const uint8_t* payload = nullptr;
        size_t consumed = 0U;
        if (decodeFrame(frame, length, header, payload, consumed) != DecodeStatus::Ok) return false;
        return ignores(header.source);
    }

    /**
     * @brief Run one debug-console line.
     * "ignore" shows the list; "ignore none" (or clear/off) empties it;
     * "ignore 1 22" or "ignore 1,22" replaces it (addresses 1-1022, up to 8).
     */
    Command command(const char* line)
    {
        if (line == nullptr) return Command::NotACommand;
        const char* p = skipSpace(line);
        static const char kWord[] = "ignore";
        for (size_t i = 0; i + 1U < sizeof(kWord); ++i, ++p)
            if (lower(*p) != kWord[i]) return Command::NotACommand;
        if (*p != '\0' && !separator(*p)) return Command::NotACommand; // "ignored", "ignorex"
        p = skipSpace(p);
        if (*p == '\0') return Command::Shown;
        if (word(p, "none") || word(p, "clear") || word(p, "off")) {
            count_ = 0U;
            return Command::Changed;
        }
        uint16_t list[kMaxEntries] = {};
        size_t n = 0U;
        while (*p != '\0') {
            if (*p < '0' || *p > '9') return Command::Invalid;
            uint32_t value = 0U;
            while (*p >= '0' && *p <= '9') {
                value = value * 10U + static_cast<uint32_t>(*p - '0');
                if (value > kAddressMask) return Command::Invalid;
                ++p;
            }
            if (*p != '\0' && !separator(*p)) return Command::Invalid;
            if (value == kSinkAddress || value >= kBroadcastAddress) return Command::Invalid;
            bool seen = false;
            for (size_t i = 0; i < n; ++i) seen = seen || list[i] == value;
            if (!seen) {
                if (n == kMaxEntries) return Command::Invalid;
                list[n++] = static_cast<uint16_t>(value);
            }
            p = skipSpace(p);
        }
        for (size_t i = 0; i < n; ++i) entries_[i] = list[i];
        count_ = n;
        return Command::Changed;
    }

    size_t count() const { return count_; }
    uint16_t entry(size_t index) const { return index < count_ ? entries_[index] : 0U; }

    /** @brief "1,22" or "none". */
    void format(char* out, size_t size) const
    {
        if (out == nullptr || size == 0U) return;
        out[0] = '\0';
        if (count_ == 0U) {
            snprintf(out, size, "none");
            return;
        }
        size_t used = 0U;
        for (size_t i = 0; i < count_ && used < size; ++i) {
            const int written = snprintf(out + used, size - used, i ? ",%u" : "%u", static_cast<unsigned>(entries_[i]));
            if (written < 0) break;
            used += static_cast<size_t>(written);
        }
    }

    void toRecord(uint8_t (&out)[kRecordLength]) const
    {
        for (auto& b : out) b = 0U;
        putU32(out, kMagic);
        out[4] = static_cast<uint8_t>(count_);
        for (size_t i = 0; i < kMaxEntries; ++i) {
            const uint16_t v = i < count_ ? entries_[i] : 0U;
            out[8U + 2U * i] = static_cast<uint8_t>(v & 0xFFU);
            out[9U + 2U * i] = static_cast<uint8_t>(v >> 8);
        }
        putU32(out + 24, checksum(out));
    }

    /** @brief Load a saved record; a blank, corrupt or invalid record leaves the filter empty and returns false. */
    bool fromRecord(const uint8_t (&in)[kRecordLength])
    {
        count_ = 0U;
        if (getU32(in) != kMagic || getU32(in + 24) != checksum(in) || in[4] > kMaxEntries) return false;
        const size_t n = in[4];
        for (size_t i = 0; i < n; ++i) {
            const uint16_t v = static_cast<uint16_t>(in[8U + 2U * i] | (in[9U + 2U * i] << 8));
            if (v == kSinkAddress || v >= kBroadcastAddress) return false;
            entries_[i] = v;
        }
        count_ = n;
        return true;
    }

private:
    static char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }
    static bool separator(char c) { return c == ' ' || c == '\t' || c == ','; }
    static const char* skipSpace(const char* p)
    {
        while (separator(*p)) ++p;
        return p;
    }
    static bool word(const char* p, const char* w)
    {
        for (; *w; ++w, ++p)
            if (lower(*p) != *w) return false;
        return *skipSpace(p) == '\0';
    }
    static void putU32(uint8_t* out, uint32_t v)
    {
        for (size_t i = 0; i < 4U; ++i) out[i] = static_cast<uint8_t>(v >> (8U * i));
    }
    static uint32_t getU32(const uint8_t* in)
    {
        return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8) |
               (static_cast<uint32_t>(in[2]) << 16) | (static_cast<uint32_t>(in[3]) << 24);
    }
    static uint32_t checksum(const uint8_t* record)
    {
        uint32_t hash = 2166136261UL; // FNV-1a over everything before the checksum
        for (size_t i = 0; i < 24U; ++i) hash = (hash ^ record[i]) * 16777619UL;
        return hash;
    }

    uint16_t entries_[kMaxEntries] = {};
    size_t count_ = 0U;
};

} // namespace Routing

#endif
