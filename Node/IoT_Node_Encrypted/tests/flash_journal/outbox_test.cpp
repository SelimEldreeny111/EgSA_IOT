/**
 * @file outbox_test.cpp
 * @brief Gateway flash outbox (UplinkOutbox) on a NOR model with real 1 -> 0 programming,
 *        sector erases and power cuts: order, reboot recovery, wrap-around drops,
 *        torn writes and damaged records.
 */
#include "../../src/storage/UplinkOutbox.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace WiotStorage;

struct FakeNor : NorFlash {
    std::vector<uint8_t> bytes;
    unsigned ticks = 0, mutations = 0, cut = 0, erases = 0;
    bool failed = false;
    explicit FakeNor(unsigned sectors) : bytes(sectors * 4096U, 255U) {}
    bool begin() override { ticks = 0; failed = false; return true; }
    bool read(uint32_t a, uint8_t* p, size_t n) override
    {
        if (ticks || failed || a + n > bytes.size()) return false;
        memcpy(p, &bytes[a], n);
        return true;
    }
    bool program(uint32_t a, const uint8_t* p, size_t n) override
    {
        assert(n && n <= 256U - (a & 255U));
        assert(!ticks);
        if (failed || a + n > bytes.size()) return false;
        ++mutations;
        const size_t count = cut == mutations ? n / 2U : n;
        for (size_t i = 0; i < count; ++i) {
            assert((bytes[a + i] & p[i]) == p[i] && "NOR programs only 1 -> 0");
            bytes[a + i] &= p[i];
        }
        if (cut == mutations) { failed = true; return false; }
        ticks = 1;
        return true;
    }
    bool erase(uint32_t a) override
    {
        assert(!(a & 4095U));
        assert(!ticks);
        ++mutations;
        ++erases;
        const size_t count = cut == mutations ? 2048U : 4096U;
        std::fill(bytes.begin() + a, bytes.begin() + a + count, 255U);
        if (cut == mutations) { failed = true; return false; }
        ticks = 3;
        return true;
    }
    Poll poll() override
    {
        if (failed) return Poll::Failed;
        if (ticks) { --ticks; return Poll::Busy; }
        return Poll::Ready;
    }
    uint32_t jedec() const override { return 0x016017U; }
    bool sleep() override { return !ticks; }
    bool wake() override { return true; }
};

namespace {
int g_pass = 0;

void check(bool ok, const char* name)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) std::exit(1);
    ++g_pass;
}

void settle(UplinkOutbox& o)
{
    for (unsigned i = 0; i < 5000U && (o.busy() || o.state() == UplinkOutbox::State::Recovering); ++i) o.step();
}

std::vector<uint8_t> payloadFor(uint32_t n, size_t length)
{
    std::vector<uint8_t> p(length);
    for (size_t i = 0; i < length; ++i) p[i] = static_cast<uint8_t>(n * 31U + i);
    return p;
}

bool put(UplinkOutbox& o, uint32_t n, size_t length, uint8_t type = 5)
{
    const auto p = payloadFor(n, length);
    const bool ok = o.append(type, static_cast<uint16_t>(n), p.data(), p.size());
    settle(o);
    return ok;
}

/** @brief Pop the oldest record and check it is message n. */
bool take(UplinkOutbox& o, uint32_t n, size_t length)
{
    OutboxView v;
    if (!o.peek(v)) return false;
    const auto p = payloadFor(n, length);
    const bool same = v.source == n && v.length == length && std::equal(p.begin(), p.end(), v.payload);
    const bool consumed = o.consume(v.sequence);
    settle(o);
    return same && consumed;
}
} // namespace

int main()
{
    {
        FakeNor flash(16);
        UplinkOutbox o(flash, 0, flash.bytes.size());
        check(o.begin(), "begins on an identified chip");
        settle(o);
        check(o.state() == UplinkOutbox::State::Ready && o.pending() == 0U, "an erased chip recovers empty");
        check(put(o, 1, 1) && put(o, 2, 222) && put(o, 3, 640, 8), "stores 1-, 222- and 640-byte uplinks");
        check(!o.append(5, 9, payloadFor(9, 641).data(), 641) && !o.append(5, 9, nullptr, 0), "rejects 0 and 641 bytes");
        check(o.pending() == 3U, "three pending");
        OutboxView v;
        check(o.peek(v) && v.type == 5 && v.source == 1 && v.length == 1, "the oldest comes first");
        check(o.consume(v.sequence), "consume");
        settle(o);
        UplinkOutbox reboot(flash, 0, flash.bytes.size());
        reboot.begin();
        settle(reboot);
        check(reboot.pending() == 2U && take(reboot, 2, 222) && take(reboot, 3, 640),
              "after a reboot the unpublished records follow in order");
        check(put(reboot, 4, 10) && reboot.peek(v) && v.source == 4 && v.sequence == 4U,
              "the sequence continues across the reboot");
    }
    {
        // 4 sectors = 16 slots; 40 uplinks while MQTT is down: the oldest are dropped.
        FakeNor flash(4);
        UplinkOutbox o(flash, 0, flash.bytes.size());
        o.begin();
        settle(o);
        for (uint32_t n = 1; n <= 40; ++n) check(put(o, n, 100), "store while the outbox wraps");
        check(o.dropped() > 0U && o.pending() + o.dropped() == 40U, "full outbox: oldest dropped, all accounted");
        const uint32_t first = 40U - o.pending() + 1U;
        bool ordered = true;
        for (uint32_t n = first; n <= 40U; ++n) ordered = ordered && take(o, n, 100);
        check(ordered && o.pending() == 0U, "the newest survive, in order");
        check(flash.erases <= 10U + 4U, "a sector is erased only when the writer enters it");
    }
    {
        // Power cut in the middle of each write step: never a half record, never a stall.
        int torn = 0;
        for (unsigned cut = 1; cut <= 30; ++cut) {
            FakeNor flash(8);
            UplinkOutbox o(flash, 0, flash.bytes.size());
            o.begin();
            settle(o);
            for (uint32_t n = 1; n <= 6; ++n) put(o, n, 300);   // 2 pages each
            flash.cut = flash.mutations + cut;
            for (uint32_t n = 7; n <= 12 && o.state() == UplinkOutbox::State::Ready; ++n) put(o, n, 300);
            flash.cut = 0;
            UplinkOutbox reboot(flash, 0, flash.bytes.size());
            reboot.begin();
            settle(reboot);
            const uint32_t before = reboot.pending();
            OutboxView v;
            uint32_t last = 0;
            bool good = true;
            while (reboot.peek(v)) {
                const auto p = payloadFor(v.source, 300);
                good = good && v.length == 300 && std::equal(p.begin(), p.end(), v.payload) && v.source > last;
                last = v.source;
                reboot.consume(v.sequence);
                settle(reboot);
            }
            good = good && before >= 6U && put(reboot, 99, 50) && reboot.peek(v) && v.source == 99;
            torn += good;
        }
        check(torn == 30, "power cut at any of 30 write steps: whole records only, writes continue");
    }
    {
        // A damaged record is skipped and counted; the next one is still delivered.
        FakeNor flash(8);
        UplinkOutbox o(flash, 0, flash.bytes.size());
        o.begin();
        settle(o);
        put(o, 1, 50);
        put(o, 2, 50);
        flash.bytes[20 + 10] = 0x00; // first record's payload byte
        UplinkOutbox reboot(flash, 0, flash.bytes.size());
        reboot.begin();
        settle(reboot);
        check(take(reboot, 2, 50) && reboot.corrupt() == 1U, "a CRC failure skips that record only");
    }
    {
        FakeNor flash(1);
        UplinkOutbox small(flash, 0, flash.bytes.size());
        check(!small.begin(), "a region below two sectors is refused");
        UplinkOutbox misaligned(flash, 100, 4096);
        check(!misaligned.begin(), "an unaligned region is refused");
    }
    std::printf("PASS %d outbox checks\n", g_pass);
    return 0;
}
