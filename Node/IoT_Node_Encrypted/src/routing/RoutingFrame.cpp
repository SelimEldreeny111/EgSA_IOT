/** @file RoutingFrame.cpp @brief Routed frame codec and UART stream parser (protocol version 5). */
#include "RoutingFrame.h"

#include <string.h>

namespace Routing {

namespace {

void putU16(uint8_t* out, uint16_t value)
{
    out[0] = static_cast<uint8_t>(value >> 8);
    out[1] = static_cast<uint8_t>(value);
}

uint16_t getU16(const uint8_t* in)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(in[0]) << 8) | in[1]);
}

bool plainControlType(MessageType type)
{
    return type == MessageType::Ack || type == MessageType::Beacon || type == MessageType::Wake;
}

bool securityValid(uint8_t version, uint8_t flags)
{
    if ((flags & SecurityFlag::kReserved) != 0U) return false;
    if (version == kSecuritySuiteNone) return flags == 0U;
    return version == kSecuritySuiteAesCbcEnvelope;
}

size_t lengthFor(uint8_t securityFlags, uint8_t payloadLength)
{
    return kHeaderLength + kSecurityHeaderLength +
           (((securityFlags & SecurityFlag::kAuthenticated) != 0U) ? kSecurityTagLength : 0U) +
           payloadLength + kCrcLength;
}

} // namespace

bool isKnownType(uint8_t code)
{
    return code >= static_cast<uint8_t>(MessageType::Data) && code <= static_cast<uint8_t>(MessageType::Wake);
}

size_t wireLength(const FrameHeader& header)
{
    return lengthFor(header.securityFlags, header.payloadLength);
}

uint8_t crc8(const uint8_t* data, size_t length)
{
    uint8_t crc = 0U;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8U; ++bit)
            crc = static_cast<uint8_t>((crc & 0x80U) ? ((crc << 1) ^ 0x07U) : (crc << 1));
    }
    return crc;
}

size_t encodeFrame(const FrameHeader& header, const uint8_t* payload, uint8_t* out, size_t capacity)
{
    if (!isKnownType(static_cast<uint8_t>(header.type)) || header.hopCount > kMaxHopCount ||
        !isAddress(header.source) || !isAddress(header.destination) || !isAddress(header.origin) ||
        !isAddress(header.finalDestination) || header.payloadLength > kMaxPayloadLength ||
        !securityValid(header.securityVersion, header.securityFlags) ||
        (plainControlType(header.type) && header.securityVersion != kSecuritySuiteNone) ||
        (header.payloadLength != 0U && payload == nullptr) ||
        (header.fragmented && header.payloadLength < kFragmentHeaderLength))
        return 0U;
    const size_t total = wireLength(header);
    if (total > kMaxFrameLength || total > capacity) return 0U;

    out[0] = static_cast<uint8_t>((kProtocolVersion << 4) | static_cast<uint8_t>(header.type));
    out[1] = header.network;
    putU16(out + 2, header.source);
    putU16(out + 4, header.destination);
    putU16(out + 6, header.origin);
    putU16(out + 8, header.finalDestination);
    putU16(out + 10, header.sequence);
    out[12] = static_cast<uint8_t>((header.hopCount & HeaderFlag::kHopMask) |
                                   (header.fragmented ? HeaderFlag::kFragmented : 0U) |
                                   (header.flood ? HeaderFlag::kFlood : 0U) |
                                   (header.sleepyOrigin ? HeaderFlag::kSleepyOrigin : 0U));
    out[13] = header.payloadLength;
    out[14] = header.securityVersion;
    out[15] = header.securityFlags;
    size_t offset = kHeaderLength + kSecurityHeaderLength;
    if ((header.securityFlags & SecurityFlag::kAuthenticated) != 0U) {
        memcpy(out + offset, header.tag, kSecurityTagLength);
        offset += kSecurityTagLength;
    }
    if (header.payloadLength != 0U) memcpy(out + offset, payload, header.payloadLength);
    offset += header.payloadLength;
    out[offset] = crc8(out, offset);
    return offset + kCrcLength;
}

DecodeStatus decodeFrame(const uint8_t* in, size_t length, FrameHeader& header,
                         const uint8_t*& payload, size_t& consumed)
{
    if (length == 0U) return DecodeStatus::NeedMore;
    if ((in[0] >> 4) != kProtocolVersion || !isKnownType(in[0] & 0x0FU)) return DecodeStatus::Invalid;
    // Reject as early as possible: source, destination, origin and final
    // destination (offsets 2, 4, 6, 8) are 10-bit addresses.
    for (size_t field = 2U; field <= 8U; field += 2U) {
        if (length > field && (in[field] & 0xFCU) != 0U) return DecodeStatus::Invalid;
    }
    if (length > 12U && (in[12] & HeaderFlag::kReserved) != 0U) return DecodeStatus::Invalid;
    if (length > 13U && in[13] > kMaxPayloadLength) return DecodeStatus::Invalid;
    if (length > 15U && !securityValid(in[14], in[15])) return DecodeStatus::Invalid;
    if (length <= 15U) return DecodeStatus::NeedMore;

    const MessageType type = static_cast<MessageType>(in[0] & 0x0FU);
    if (plainControlType(type) && in[14] != kSecuritySuiteNone) return DecodeStatus::Invalid;
    const bool fragmented = (in[12] & HeaderFlag::kFragmented) != 0U;
    if (fragmented && in[13] < kFragmentHeaderLength) return DecodeStatus::Invalid;
    const size_t total = lengthFor(in[15], in[13]);
    if (total > kMaxFrameLength) return DecodeStatus::Invalid;
    if (length < total) return DecodeStatus::NeedMore;
    if (crc8(in, total - kCrcLength) != in[total - kCrcLength]) return DecodeStatus::Invalid;

    size_t offset = kHeaderLength + kSecurityHeaderLength;
    header.type = type;
    header.network = in[1];
    header.source = getU16(in + 2);
    header.destination = getU16(in + 4);
    header.origin = getU16(in + 6);
    header.finalDestination = getU16(in + 8);
    header.sequence = getU16(in + 10);
    header.hopCount = static_cast<uint8_t>(in[12] & HeaderFlag::kHopMask);
    header.fragmented = fragmented;
    header.flood = (in[12] & HeaderFlag::kFlood) != 0U;
    header.sleepyOrigin = (in[12] & HeaderFlag::kSleepyOrigin) != 0U;
    header.payloadLength = in[13];
    header.securityVersion = in[14];
    header.securityFlags = in[15];
    if ((header.securityFlags & SecurityFlag::kAuthenticated) != 0U) {
        memcpy(header.tag, in + offset, kSecurityTagLength);
        offset += kSecurityTagLength;
    } else {
        memset(header.tag, 0, sizeof(header.tag));
    }
    payload = in + offset;
    if (fragmented) {
        const uint8_t index = payload[0];
        const uint8_t count = payload[1];
        if (count < 2U || count > kMaxFragments || index >= count) return DecodeStatus::Invalid;
    }
    consumed = total;
    return DecodeStatus::Ok;
}

void FrameParser::dropFront(size_t count)
{
    if (count >= length_) {
        dropped_ += static_cast<uint32_t>(length_);
        length_ = 0U;
        return;
    }
    memmove(buffer_, buffer_ + count, length_ - count);
    length_ -= count;
    dropped_ += static_cast<uint32_t>(count);
}

bool FrameParser::push(uint8_t value, uint32_t nowMs)
{
    if (length_ != 0U && nowMs - lastByteMs_ > staleTimeoutMs_) dropFront(length_);
    lastByteMs_ = nowMs;
    if (length_ == sizeof(buffer_)) dropFront(1U);
    buffer_[length_++] = value;
    while (length_ != 0U) {
        FrameHeader header;
        const uint8_t* payload = nullptr;
        size_t consumed = 0U;
        const DecodeStatus status = decodeFrame(buffer_, length_, header, payload, consumed);
        if (status == DecodeStatus::NeedMore) return false;
        if (status == DecodeStatus::Invalid) {
            dropFront(1U); // resynchronise on the next byte
            continue;
        }
        memcpy(frame_, buffer_, consumed);
        frameLength_ = consumed;
        memmove(buffer_, buffer_ + consumed, length_ - consumed);
        length_ -= consumed;
        return true;
    }
    return false;
}

} // namespace Routing
