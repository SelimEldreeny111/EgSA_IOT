/** @file UplinkOutbox.cpp @brief Commit-last ring of uplinks on NOR flash (see UplinkOutbox.h). */
#include "UplinkOutbox.h"
#include "TelemetryJournal.h" // read32 / write32 on-flash helpers
#include <string.h>

namespace WiotStorage {
namespace {
constexpr uint32_t SlotsPerSector = UplinkOutbox::Sector / UplinkOutbox::Slot;
constexpr uint8_t kMagic0 = 'W', kMagic1 = 'O', kVersion = 1U, kPending = 0xFFU, kPublished = 0x00U;
constexpr uint32_t kRecoverySlotsPerStep = 32U;

uint16_t read16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
void write16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }

uint32_t crcUpdate(uint32_t crc, const uint8_t* p, size_t n)
{
    while (n--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8U; ++i) crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return crc;
}

/** @brief CRC-32 over the header (without the state byte and the CRC itself) and the payload. */
uint32_t recordCrc(const uint8_t* header, const uint8_t* payload, uint16_t length)
{
    uint32_t crc = crcUpdate(0xFFFFFFFFU, header, 3U);   // magic, version
    crc = crcUpdate(crc, header + 4, 12U);              // sequence, type, source, length
    return ~crcUpdate(crc, payload, length);
}
} // namespace

UplinkOutbox::UplinkOutbox(NorFlash& flash, uint32_t base, uint32_t bytes)
    : flash_(flash), base_(base), slots_((base % Sector || bytes % Sector) ? 0U : bytes / Slot)
{
}

bool UplinkOutbox::begin()
{
    op_ = Op::Idle;
    writing_ = peeked_ = anyRecord_ = false;
    head_ = tail_ = pending_ = dropped_ = corrupt_ = scan_ = 0U;
    maxSequence_ = maxSlot_ = minPendingSequence_ = minPendingSlot_ = 0U;
    nextSequence_ = 1U;
    if (slots_ < 2U * SlotsPerSector || !flash_.begin()) {
        state_ = State::Disabled;
        return false;
    }
    state_ = State::Recovering;
    return true;
}

bool UplinkOutbox::readHeader(uint32_t slot, uint8_t* header)
{
    return flash_.read(slotAddress(slot), header, HeaderSize);
}

bool UplinkOutbox::headerValid(const uint8_t* h) const
{
    const uint16_t length = read16(h + 12);
    return h[0] == kMagic0 && h[1] == kMagic1 && h[2] == kVersion && (h[3] == kPending || h[3] == kPublished) &&
           length >= 1U && length <= MaxPayload;
}

bool UplinkOutbox::slotErased(uint32_t slot)
{
    uint8_t chunk[64];
    for (uint32_t offset = 0; offset < Slot; offset += sizeof(chunk)) {
        if (!flash_.read(slotAddress(slot) + offset, chunk, sizeof(chunk))) return false;
        for (uint8_t b : chunk)
            if (b != 0xFFU) return false;
    }
    return true;
}

void UplinkOutbox::recoverChunk()
{
    uint8_t h[HeaderSize];
    for (uint32_t k = 0; k < kRecoverySlotsPerStep && scan_ < slots_; ++k, ++scan_) {
        if (!readHeader(scan_, h)) { fail(); return; }
        if (!headerValid(h)) continue;
        const uint32_t sequence = read32(h + 4);
        if (!anyRecord_ || sequence > maxSequence_) { maxSequence_ = sequence; maxSlot_ = scan_; }
        anyRecord_ = true;
        if (h[3] == kPending) {
            ++pending_;
            if (minPendingSequence_ == 0U || sequence < minPendingSequence_) {
                minPendingSequence_ = sequence;
                minPendingSlot_ = scan_;
            }
        }
    }
    if (scan_ < slots_) return;
    head_ = anyRecord_ ? next(maxSlot_) : 0U;
    nextSequence_ = anyRecord_ ? maxSequence_ + 1U : 1U;
    tail_ = pending_ ? minPendingSlot_ : head_;
    state_ = State::Ready;
}

bool UplinkOutbox::accepting() const
{
    return state_ == State::Ready && op_ == Op::Idle && !writing_;
}

bool UplinkOutbox::append(uint8_t type, uint16_t source, const uint8_t* payload, size_t length)
{
    if (!accepting() || payload == nullptr || length == 0U || length > MaxPayload) return false;
    peeked_ = false; // the image buffer now holds this record
    memset(image_, 0xFF, sizeof(image_));
    image_[0] = kMagic0;
    image_[1] = kMagic1;
    image_[2] = kVersion;
    image_[3] = kPending;
    write32(image_ + 4, nextSequence_);
    image_[8] = type;
    write16(image_ + 10, source);
    write16(image_ + 12, static_cast<uint16_t>(length));
    memcpy(image_ + HeaderSize, payload, length);
    write32(image_ + 16, recordCrc(image_, payload, static_cast<uint16_t>(length)));
    writing_ = true;
    startWrite();
    return state_ != State::Fault;
}

void UplinkOutbox::startWrite()
{
    // Find an erased slot at the head: a new sector is erased first (dropping any
    // unpublished records it still holds); a dirty slot inside a sector (a torn write
    // before a reset) is skipped.
    for (uint32_t guard = 0; guard <= SlotsPerSector; ++guard) {
        if (head_ % SlotsPerSector == 0U) {
            uint8_t h[HeaderSize];
            for (uint32_t s = head_; s < head_ + SlotsPerSector; ++s) {
                if (!readHeader(s, h)) { fail(); return; }
                if (headerValid(h) && h[3] == kPending && pending_ > 0U) { --pending_; ++dropped_; }
            }
            const uint32_t sectorEnd = head_ + SlotsPerSector;
            const bool tailInSector = tail_ >= head_ && tail_ < sectorEnd;
            if (pending_ == 0U) tail_ = head_;
            else if (tailInSector) tail_ = sectorEnd % slots_;
            writeSlot_ = head_;
            op_ = Op::Erase;
            if (!flash_.erase(slotAddress(head_))) fail();
            return;
        }
        if (slotErased(head_)) break;
        ++corrupt_;
        head_ = next(head_);
        if (pending_ == 0U) tail_ = head_;
    }
    writeSlot_ = head_;
    const uint32_t used = HeaderSize + read16(image_ + 12);
    pagesLeft_ = static_cast<uint8_t>((used + Page - 1U) / Page);
    op_ = Op::Program;
    issueNextPage();
}

void UplinkOutbox::issueNextPage()
{
    const uint32_t page = pagesLeft_ - 1U; // header page (0) last: commit-last
    if (!flash_.program(slotAddress(writeSlot_) + page * Page, image_ + page * Page, Page)) fail();
}

void UplinkOutbox::step()
{
    if (state_ == State::Disabled || state_ == State::Fault) return;
    if (op_ == Op::Idle) {
        if (state_ == State::Recovering) recoverChunk();
        return;
    }
    const Poll poll = flash_.poll();
    if (poll == Poll::Busy) return;
    if (poll == Poll::Failed) { fail(); return; }
    switch (op_) {
    case Op::Erase: {
        const uint32_t used = HeaderSize + read16(image_ + 12);
        pagesLeft_ = static_cast<uint8_t>((used + Page - 1U) / Page);
        op_ = Op::Program;
        issueNextPage();
        break;
    }
    case Op::Program:
        if (--pagesLeft_ > 0U) {
            issueNextPage();
            break;
        }
        op_ = Op::Idle;
        writing_ = false;
        if (pending_++ == 0U) tail_ = writeSlot_;
        head_ = next(writeSlot_);
        ++nextSequence_;
        break;
    case Op::MarkConsumed:
        op_ = Op::Idle;
        peeked_ = false;
        if (pending_ > 0U) --pending_;
        tail_ = pending_ ? next(peekedSlot_) : head_;
        break;
    default:
        op_ = Op::Idle;
        break;
    }
}

bool UplinkOutbox::peek(OutboxView& view)
{
    if (state_ != State::Ready || op_ != Op::Idle || writing_ || pending_ == 0U) return false;
    uint8_t* h = image_;
    // A full ring has tail == head with every slot pending: emptiness comes from the
    // count, and at most one lap is scanned.
    for (uint32_t guard = 0; guard < slots_ && pending_ > 0U; ++guard) {
        if (!readHeader(tail_, h)) { fail(); return false; }
        if (!headerValid(h) || h[3] != kPending) { tail_ = next(tail_); continue; }
        const uint16_t length = read16(h + 12);
        if (!flash_.read(slotAddress(tail_) + HeaderSize, image_ + HeaderSize, length)) { fail(); return false; }
        if (read32(h + 16) != recordCrc(h, image_ + HeaderSize, length)) {
            ++corrupt_;
            --pending_;
            tail_ = next(tail_);
            continue;
        }
        view.sequence = read32(h + 4);
        view.type = h[8];
        view.source = read16(h + 10);
        view.length = length;
        view.payload = image_ + HeaderSize;
        peeked_ = true;
        peekedSlot_ = tail_;
        peekedSequence_ = view.sequence;
        return true;
    }
    pending_ = 0U; // a lap without a pending record: the count was stale
    tail_ = head_;
    return false;
}

bool UplinkOutbox::consume(uint32_t sequence)
{
    if (!peeked_ || sequence != peekedSequence_ || op_ != Op::Idle || state_ != State::Ready) return false;
    static const uint8_t published = kPublished;
    op_ = Op::MarkConsumed;
    if (!flash_.program(slotAddress(peekedSlot_) + 3U, &published, 1U)) {
        fail();
        return false;
    }
    return true;
}

void UplinkOutbox::fail()
{
    state_ = State::Fault;
    op_ = Op::Idle;
    writing_ = false;
    peeked_ = false;
}

} // namespace WiotStorage
