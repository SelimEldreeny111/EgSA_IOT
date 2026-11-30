/**
 * @file UplinkOutbox.h
 * @brief Gateway flash outbox (WIOT_ROUTING_DESIGN.md section 5.7): node uplinks kept
 *        on the S25FL064L while MQTT is down, published oldest first after reconnect.
 *
 * A ring of 1 KiB slots. Each slot holds one uplink: a 20-byte header, then up to
 * 640 payload bytes, protected by a CRC-32. Pages are programmed payload first and
 * the header page last, so a power cut leaves either a complete record or a slot
 * whose header is still erased. Publishing clears one state byte in the header
 * (a NOR 1 -> 0 program, no erase). A sector is erased only when the writer
 * reaches it; if it still holds unpublished records, they are dropped and counted.
 * Every call does one bounded step; the caller never waits for program or erase.
 */
#ifndef WIOT_UPLINK_OUTBOX_H
#define WIOT_UPLINK_OUTBOX_H
#include "NorFlash.h"
#include <stddef.h>
#include <stdint.h>

namespace WiotStorage {

/** @brief One stored uplink, valid until the next call that writes (append, step, consume). */
struct OutboxView {
    uint32_t sequence = 0;   ///< outbox order, increasing across reboots
    uint8_t type = 0;        ///< LoraPayloadType of the uplink
    uint16_t source = 0;     ///< origin node
    uint16_t length = 0;
    const uint8_t* payload = nullptr;
};

class UplinkOutbox {
public:
    static constexpr uint32_t Sector = 4096U, Slot = 1024U, Page = 256U, MaxPayload = 640U;
    static constexpr uint32_t HeaderSize = 20U, ImageSize = 768U; ///< header + payload fit 3 pages
    enum class State : uint8_t { Disabled, Recovering, Ready, Fault };

    /** @param base First byte of the outbox region (sector aligned). @param bytes Region size (whole sectors). */
    UplinkOutbox(NorFlash& flash, uint32_t base, uint32_t bytes);
    /** @brief Identify the flash and start the cooperative recovery scan. @return False without a usable chip. */
    bool begin();
    /** @brief One bounded unit of work: a recovery chunk, or one program/erase completion. */
    void step();
    /** @brief Ready, and no record is being written: append() would be accepted now. */
    bool accepting() const;
    /** @brief Start storing one uplink (1..640 bytes). Durable only after later step() calls. */
    bool append(uint8_t type, uint16_t source, const uint8_t* payload, size_t length);
    /** @brief The oldest unpublished record (reads and checks it). False when none or busy. */
    bool peek(OutboxView& view);
    /** @brief Mark the record returned by peek() as published. */
    bool consume(uint32_t sequence);

    State state() const { return state_; }
    bool busy() const { return op_ != Op::Idle; }
    uint32_t pending() const { return pending_; }
    uint32_t dropped() const { return dropped_; }    ///< unpublished records overwritten (outbox full)
    uint32_t corrupt() const { return corrupt_; }    ///< torn or damaged slots skipped
    uint32_t capacity() const { return slots_; }

private:
    enum class Op : uint8_t { Idle, Erase, Program, MarkConsumed };
    uint32_t slotAddress(uint32_t slot) const { return base_ + slot * Slot; }
    uint32_t next(uint32_t slot) const { return (slot + 1U) % slots_; }
    bool readHeader(uint32_t slot, uint8_t* header);
    bool headerValid(const uint8_t* header) const;
    bool slotErased(uint32_t slot);
    void recoverChunk();
    void startWrite();
    void issueNextPage();
    void fail();

    NorFlash& flash_;
    const uint32_t base_, slots_;
    State state_ = State::Disabled;
    Op op_ = Op::Idle;
    uint32_t head_ = 0, tail_ = 0, pending_ = 0, nextSequence_ = 1;
    uint32_t dropped_ = 0, corrupt_ = 0;
    // Recovery
    uint32_t scan_ = 0, maxSequence_ = 0, maxSlot_ = 0, minPendingSequence_ = 0, minPendingSlot_ = 0;
    bool anyRecord_ = false;
    // Write in progress
    bool writing_ = false;
    uint32_t writeSlot_ = 0;
    uint8_t pagesLeft_ = 0;    ///< pages still to program, header page last
    uint8_t image_[ImageSize] = {};
    uint32_t peekedSequence_ = 0, peekedSlot_ = 0;
    bool peeked_ = false;
};

} // namespace WiotStorage
#endif
