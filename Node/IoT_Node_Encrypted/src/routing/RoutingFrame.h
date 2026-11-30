/**
 * @file RoutingFrame.h
 * @brief WIOT routed LoRa frame, protocol version 5 (DDS-SF-14-00-24 tables 2-4).
 *
 * Wire layout, all multi-byte fields big-endian:
 *
 *   0  Type            bits 7-4 protocol version (5), bits 3-0 message type
 *   1  Network ID      routing domain (1-254)
 *   2  Source          node transmitting this hop        (10-bit address)
 *   4  Destination     next hop, 0x3FF = broadcast
 *   6  Origin          node that created the message
 *   8  Final dest.     target node; 0x000 = server sink for uplinks
 *  10  Sequence        origin-scoped counter
 *  12  Hop/flags       bits 2-0 hop count, bit 3 FRAG, bit 4 FLOOD, bit 5 SLEEPY origin
 *  13  Length          payload bytes after the security header
 *  14  Sec. version    0 = none, 1 = AES-128-CBC application envelope
 *  15  Sec. flags      bit 0 encrypted, bit 1 authenticated (4-byte tag follows)
 *  16  [tag 4 bytes]   only with the authenticated flag
 *      payload         Length bytes (FRAG: index, count, then data)
 *      CRC-8           poly 0x07, init 0, no reflection, over every preceding byte
 *
 * Portable C++14: no Arduino, HAL or heap. Used by both firmwares, the host
 * simulator and the tests; the server has a byte-identical Python codec.
 */
#ifndef WIOT_ROUTING_FRAME_H
#define WIOT_ROUTING_FRAME_H

#include <stddef.h>
#include <stdint.h>

namespace Routing {

constexpr uint8_t kProtocolVersion = 5U;

constexpr uint16_t kAddressMask = 0x03FFU;
constexpr uint16_t kSinkAddress = 0x0000U;      ///< Final destination of every uplink.
constexpr uint16_t kBroadcastAddress = 0x03FFU; ///< Next hop or final destination "everyone".

constexpr size_t kHeaderLength = 14U;
constexpr size_t kSecurityHeaderLength = 2U;
constexpr size_t kSecurityTagLength = 4U;
constexpr size_t kCrcLength = 1U;
constexpr size_t kMaxFrameLength = 240U;
constexpr size_t kMaxPayloadLength =
    kMaxFrameLength - kHeaderLength - kSecurityHeaderLength - kCrcLength; // 223
constexpr size_t kFragmentHeaderLength = 2U;
constexpr size_t kMaxFragmentData = kMaxPayloadLength - kFragmentHeaderLength; // 221
constexpr size_t kMaxMessageLength = 640U;
constexpr uint8_t kMaxFragments =
    static_cast<uint8_t>((kMaxMessageLength + kMaxFragmentData - 1U) / kMaxFragmentData); // 3
constexpr uint8_t kMaxHopCount = 7U;
constexpr size_t kCommandLifetimeLength = 2U; ///< CMD payload prefix: remaining lifetime, seconds.

enum class MessageType : uint8_t {
    Data = 1,
    Command = 2,
    CommandResult = 3,
    Beacon = 4,
    Status = 5,
    Ack = 6,
    JoinRequest = 7, ///< Reserved (DDS: not implemented).
    JoinAccept = 8,  ///< Reserved (DDS: not implemented).
    Wake = 9,        ///< WOR wake probe on the last hop (later phase).
};

namespace HeaderFlag {
constexpr uint8_t kHopMask = 0x07U;
constexpr uint8_t kFragmented = 0x08U;
constexpr uint8_t kFlood = 0x10U;
constexpr uint8_t kSleepyOrigin = 0x20U;
constexpr uint8_t kReserved = 0xC0U;
}

namespace SecurityFlag {
constexpr uint8_t kEncrypted = 0x01U;
constexpr uint8_t kAuthenticated = 0x02U;
constexpr uint8_t kReserved = 0xFCU;
}

constexpr uint8_t kSecuritySuiteNone = 0U;
constexpr uint8_t kSecuritySuiteAesCbcEnvelope = 1U;

enum class AckStatus : uint8_t {
    Accepted = 0,
    Duplicate = 1,
    QueueFull = 2,
    NoRoute = 3,
};

struct FrameHeader {
    MessageType type = MessageType::Data;
    uint8_t network = 0;
    uint16_t source = 0;
    uint16_t destination = 0;
    uint16_t origin = 0;
    uint16_t finalDestination = 0;
    uint16_t sequence = 0;
    uint8_t hopCount = 0;
    bool fragmented = false;
    bool flood = false;
    bool sleepyOrigin = false;
    uint8_t payloadLength = 0;
    uint8_t securityVersion = kSecuritySuiteNone;
    uint8_t securityFlags = 0;
    uint8_t tag[kSecurityTagLength] = {0, 0, 0, 0};
};

/** @brief True for a defined message type code. */
bool isKnownType(uint8_t code);
/** @brief True for a 10-bit address (top six bits clear). */
inline bool isAddress(uint16_t value) { return (value & ~kAddressMask) == 0U; }
/** @brief Total wire length of a frame with this header. */
size_t wireLength(const FrameHeader& header);
/** @brief CRC-8, polynomial 0x07, init 0x00, no reflection, no final XOR. */
uint8_t crc8(const uint8_t* data, size_t length);
/** @brief Encode one frame; returns its length, or 0 if the header is invalid or it does not fit. */
size_t encodeFrame(const FrameHeader& header, const uint8_t* payload, uint8_t* out, size_t capacity);

enum class DecodeStatus : uint8_t { Ok, NeedMore, Invalid };

/**
 * @brief Decode the frame that starts at @p in.
 * @param consumed On Ok, the frame's wire length.
 * @param payload  On Ok, points at the payload inside @p in.
 * NeedMore means the bytes so far are a valid prefix; Invalid means byte 0 cannot start a frame.
 */
DecodeStatus decodeFrame(const uint8_t* in, size_t length, FrameHeader& header,
                         const uint8_t*& payload, size_t& consumed);

/**
 * @brief Recovers frames from the radio UART byte stream (transparent E32/AS32 mode).
 *
 * Frames carry no sync word: the strict header checks (version nibble, type,
 * reserved bits, five 10-bit addresses) plus the CRC make a false start very
 * unlikely, and an invalid start byte is dropped and scanning resumes at the
 * next byte. A frame not completed within the stale timeout is discarded.
 */
class FrameParser {
public:
    explicit FrameParser(uint32_t staleTimeoutMs = 2000U) : staleTimeoutMs_(staleTimeoutMs) {}
    void reset() { length_ = 0U; }
    /** @brief Feed one byte; true when frame()/frameLength() hold one complete valid frame. */
    bool push(uint8_t value, uint32_t nowMs);
    const uint8_t* frame() const { return frame_; }
    size_t frameLength() const { return frameLength_; }
    uint32_t droppedBytes() const { return dropped_; }
    /** @brief True while a frame is partially received (used for listen-before-talk). */
    bool receiving() const { return length_ > 0U; }

private:
    void dropFront(size_t count);
    uint8_t buffer_[kMaxFrameLength] = {};
    uint8_t frame_[kMaxFrameLength] = {};
    size_t length_ = 0U;
    size_t frameLength_ = 0U;
    uint32_t lastByteMs_ = 0U;
    uint32_t dropped_ = 0U;
    uint32_t staleTimeoutMs_;
};

/** @brief Serial-number comparison (RFC 1982 style): true if @p a is newer than @p b. */
inline bool sequenceNewer(uint16_t a, uint16_t b)
{
    const uint16_t delta = static_cast<uint16_t>(a - b);
    return delta != 0U && delta < 0x8000U;
}

} // namespace Routing

#endif
