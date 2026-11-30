"""WIOT routed LoRa frame, protocol version 5 (server side).

Byte-identical twin of the firmware codec in
Node/IoT_Node_Encrypted/src/routing/RoutingFrame.{h,cpp}; both are checked
against the same golden vectors (Node/.../tests/routing/golden_vectors.json).

Wire layout (big-endian):
    0  type        bits 7-4 protocol version (5), bits 3-0 message type
    1  network     routing domain
    2  source      node transmitting this hop       (10-bit address)
    4  destination next hop, 0x3FF = broadcast
    6  origin      node that created the message
    8  final dest. target node, 0x000 = server sink for uplinks
   10  sequence    origin-scoped counter
   12  hop/flags   bits 2-0 hop count, bit 3 FRAG, bit 4 FLOOD, bit 5 SLEEPY
   13  length      payload bytes after the security header
   14  sec. version, 15 sec. flags, [4-byte tag], payload, CRC-8
"""
from __future__ import annotations

from dataclasses import dataclass, field
from enum import IntEnum
import struct

PROTOCOL_VERSION = 5
ADDRESS_MASK = 0x03FF
SINK_ADDRESS = 0x0000
BROADCAST_ADDRESS = 0x03FF
HEADER_LENGTH = 14
SECURITY_HEADER_LENGTH = 2
SECURITY_TAG_LENGTH = 4
CRC_LENGTH = 1
MAX_FRAME_LENGTH = 240
MAX_PAYLOAD_LENGTH = MAX_FRAME_LENGTH - HEADER_LENGTH - SECURITY_HEADER_LENGTH - CRC_LENGTH  # 223
FRAGMENT_HEADER_LENGTH = 2
MAX_FRAGMENT_DATA = MAX_PAYLOAD_LENGTH - FRAGMENT_HEADER_LENGTH  # 221
MAX_MESSAGE_LENGTH = 640
MAX_FRAGMENTS = (MAX_MESSAGE_LENGTH + MAX_FRAGMENT_DATA - 1) // MAX_FRAGMENT_DATA  # 3
MAX_HOP_COUNT = 7

FLAG_HOP_MASK = 0x07
FLAG_FRAGMENTED = 0x08
FLAG_FLOOD = 0x10
FLAG_SLEEPY_ORIGIN = 0x20
FLAG_RESERVED = 0xC0

SECURITY_ENCRYPTED = 0x01
SECURITY_AUTHENTICATED = 0x02
SECURITY_RESERVED = 0xFC
SUITE_NONE = 0
SUITE_AES_CBC_ENVELOPE = 1

NO_RANK = 0xFF


class MessageType(IntEnum):
    DATA = 1
    COMMAND = 2
    COMMAND_RESULT = 3
    BEACON = 4
    STATUS = 5
    ACK = 6
    JOIN_REQUEST = 7
    JOIN_ACCEPT = 8
    WAKE = 9


class AckStatus(IntEnum):
    ACCEPTED = 0
    DUPLICATE = 1
    QUEUE_FULL = 2
    NO_ROUTE = 3


PLAIN_CONTROL_TYPES = {MessageType.ACK, MessageType.BEACON, MessageType.WAKE}


class FrameError(ValueError):
    """A frame that is malformed or does not fit the protocol."""


@dataclass
class Frame:
    type: MessageType
    network: int
    source: int
    destination: int
    origin: int
    final_destination: int
    sequence: int
    hop_count: int
    payload: bytes = b''
    fragmented: bool = False
    flood: bool = False
    sleepy_origin: bool = False
    security_version: int = SUITE_NONE
    security_flags: int = 0
    tag: bytes = field(default=b'')

    @property
    def is_uplink(self) -> bool:
        return self.type in (MessageType.DATA, MessageType.STATUS, MessageType.COMMAND_RESULT)

    @property
    def fragment(self) -> tuple[int, int] | None:
        """(index, count) of a fragment, None when the frame is not fragmented."""
        return (self.payload[0], self.payload[1]) if self.fragmented else None


def crc8(data: bytes) -> int:
    """CRC-8, polynomial 0x07, init 0x00, no reflection, no final XOR."""
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def _is_address(value: int) -> bool:
    return 0 <= value <= ADDRESS_MASK


def _security_valid(version: int, flags: int) -> bool:
    if flags & SECURITY_RESERVED:
        return False
    if version == SUITE_NONE:
        return flags == 0
    return version == SUITE_AES_CBC_ENVELOPE


def wire_length(security_flags: int, payload_length: int) -> int:
    tag = SECURITY_TAG_LENGTH if security_flags & SECURITY_AUTHENTICATED else 0
    return HEADER_LENGTH + SECURITY_HEADER_LENGTH + tag + payload_length + CRC_LENGTH


def encode_frame(frame: Frame) -> bytes:
    """Encode one frame; raises FrameError when it violates the protocol."""
    payload = bytes(frame.payload)
    if not isinstance(frame.type, MessageType):
        raise FrameError('unknown message type')
    if not 0 <= frame.hop_count <= MAX_HOP_COUNT:
        raise FrameError('hop count out of range')
    for name in ('source', 'destination', 'origin', 'final_destination'):
        if not _is_address(getattr(frame, name)):
            raise FrameError(f'{name} is not a 10-bit address')
    if not 0 <= frame.sequence <= 0xFFFF or not 0 <= frame.network <= 0xFF:
        raise FrameError('sequence or network out of range')
    if len(payload) > MAX_PAYLOAD_LENGTH:
        raise FrameError('payload longer than 223 bytes')
    if not _security_valid(frame.security_version, frame.security_flags):
        raise FrameError('invalid security header')
    if frame.type in PLAIN_CONTROL_TYPES and frame.security_version != SUITE_NONE:
        raise FrameError('ACK, beacon and wake frames are plain')
    if frame.fragmented and len(payload) < FRAGMENT_HEADER_LENGTH:
        raise FrameError('fragment without fragment header')
    authenticated = bool(frame.security_flags & SECURITY_AUTHENTICATED)
    if authenticated and len(frame.tag) != SECURITY_TAG_LENGTH:
        raise FrameError('authenticated frame needs a 4-byte tag')
    flags = (frame.hop_count & FLAG_HOP_MASK) | (FLAG_FRAGMENTED if frame.fragmented else 0) \
        | (FLAG_FLOOD if frame.flood else 0) | (FLAG_SLEEPY_ORIGIN if frame.sleepy_origin else 0)
    body = struct.pack('>BBHHHHHBBBB', (PROTOCOL_VERSION << 4) | int(frame.type), frame.network,
                       frame.source, frame.destination, frame.origin, frame.final_destination,
                       frame.sequence, flags, len(payload), frame.security_version, frame.security_flags)
    if authenticated:
        body += bytes(frame.tag)
    body += payload
    return body + bytes([crc8(body)])


def decode_frame(data: bytes) -> Frame:
    """Decode exactly one complete frame; raises FrameError otherwise."""
    data = bytes(data)
    if len(data) < HEADER_LENGTH + SECURITY_HEADER_LENGTH + CRC_LENGTH:
        raise FrameError('frame too short')
    if data[0] >> 4 != PROTOCOL_VERSION:
        raise FrameError('not a protocol version 5 frame')
    code = data[0] & 0x0F
    try:
        message_type = MessageType(code)
    except ValueError as exc:
        raise FrameError('unknown message type') from exc
    for offset in (2, 4, 6, 8):
        if data[offset] & 0xFC:
            raise FrameError('address wider than 10 bits')
    flags = data[12]
    if flags & FLAG_RESERVED:
        raise FrameError('reserved header bits set')
    payload_length = data[13]
    if payload_length > MAX_PAYLOAD_LENGTH:
        raise FrameError('payload longer than 223 bytes')
    security_version, security_flags = data[14], data[15]
    if not _security_valid(security_version, security_flags):
        raise FrameError('invalid security header')
    if message_type in PLAIN_CONTROL_TYPES and security_version != SUITE_NONE:
        raise FrameError('ACK, beacon and wake frames are plain')
    fragmented = bool(flags & FLAG_FRAGMENTED)
    if fragmented and payload_length < FRAGMENT_HEADER_LENGTH:
        raise FrameError('fragment without fragment header')
    total = wire_length(security_flags, payload_length)
    if len(data) != total:
        raise FrameError(f'length {len(data)} does not match the header ({total})')
    if crc8(data[:-1]) != data[-1]:
        raise FrameError('CRC mismatch')
    offset = HEADER_LENGTH + SECURITY_HEADER_LENGTH
    tag = b''
    if security_flags & SECURITY_AUTHENTICATED:
        tag = data[offset:offset + SECURITY_TAG_LENGTH]
        offset += SECURITY_TAG_LENGTH
    payload = data[offset:offset + payload_length]
    if fragmented:
        index, count = payload[0], payload[1]
        if count < 2 or count > MAX_FRAGMENTS or index >= count:
            raise FrameError('invalid fragment index/count')
    _, network, source, destination, origin, final_destination, sequence = struct.unpack('>BBHHHHH', data[:12])
    return Frame(type=message_type, network=network, source=source, destination=destination, origin=origin,
                 final_destination=final_destination, sequence=sequence, hop_count=flags & FLAG_HOP_MASK,
                 payload=payload, fragmented=fragmented, flood=bool(flags & FLAG_FLOOD),
                 sleepy_origin=bool(flags & FLAG_SLEEPY_ORIGIN), security_version=security_version,
                 security_flags=security_flags, tag=tag)


@dataclass
class Beacon:
    gateway: int
    rank: int
    parent: int
    utc_valid: bool
    accepting: bool
    utc: int
    children: int

    @property
    def withdrawn(self) -> bool:
        return self.rank == NO_RANK


def parse_beacon(frame: Frame) -> Beacon:
    if frame.type != MessageType.BEACON or len(frame.payload) < 11:
        raise FrameError('not a beacon')
    gateway, rank, parent, flags, utc, children = struct.unpack('>HBHBIB', frame.payload[:11])
    return Beacon(gateway, rank, parent, bool(flags & 0x01), bool(flags & 0x02), utc, children)


def parse_ack(frame: Frame) -> tuple[AckStatus, int | None]:
    """(status, fragment index or None)."""
    if frame.type != MessageType.ACK or not frame.payload:
        raise FrameError('not an ACK')
    fragment = frame.payload[1] if len(frame.payload) >= 2 else None
    return AckStatus(frame.payload[0]), fragment


def command_lifetime_seconds(frame: Frame) -> int:
    """Remaining lifetime carried in front of a command's envelope."""
    if frame.type != MessageType.COMMAND or len(frame.payload) < 2:
        raise FrameError('not a command')
    return struct.unpack('>H', frame.payload[:2])[0]


class FrameParser:
    """Recovers frames from a byte stream (same rules as the firmware parser)."""

    def __init__(self):
        self._buffer = bytearray()
        self.dropped = 0

    def feed(self, data: bytes) -> list[bytes]:
        frames = []
        for byte in data:
            self._buffer.append(byte)
            if len(self._buffer) > MAX_FRAME_LENGTH:
                del self._buffer[0]
                self.dropped += 1
            while self._buffer:
                status = self._status(self._buffer)
                if status == 'need':
                    break
                if status == 'invalid':
                    del self._buffer[0]
                    self.dropped += 1
                    continue
                frames.append(bytes(self._buffer[:status]))
                del self._buffer[:status]
                break
        return frames

    @staticmethod
    def _status(buf: bytearray):
        if buf[0] >> 4 != PROTOCOL_VERSION or not 1 <= (buf[0] & 0x0F) <= 9:
            return 'invalid'
        for offset in (2, 4, 6, 8):
            if len(buf) > offset and buf[offset] & 0xFC:
                return 'invalid'
        if len(buf) > 12 and buf[12] & FLAG_RESERVED:
            return 'invalid'
        if len(buf) > 13 and buf[13] > MAX_PAYLOAD_LENGTH:
            return 'invalid'
        if len(buf) > 15 and not _security_valid(buf[14], buf[15]):
            return 'invalid'
        if len(buf) <= 15:
            return 'need'
        total = wire_length(buf[15], buf[13])
        if total > MAX_FRAME_LENGTH:
            return 'invalid'
        if len(buf) < total:
            return 'need'
        try:
            decode_frame(bytes(buf[:total]))
        except FrameError:
            return 'invalid'
        return total
