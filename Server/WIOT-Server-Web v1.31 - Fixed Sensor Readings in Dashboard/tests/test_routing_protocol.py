"""Routed frame codec (routing_protocol.py) against the firmware's golden vectors."""
from pathlib import Path
import json
import sys
import unittest

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER))
import routing_protocol as rp  # noqa: E402

VECTORS = SERVER.parents[1] / 'Node' / 'IoT_Node_Encrypted' / 'tests' / 'routing' / 'golden_vectors.json'


def frame_from(vector):
    return rp.Frame(type=rp.MessageType(vector['type']), network=vector['network'], source=vector['source'],
                    destination=vector['destination'], origin=vector['origin'],
                    final_destination=vector['final_destination'], sequence=vector['sequence'],
                    hop_count=vector['hop_count'], payload=bytes.fromhex(vector['payload']),
                    fragmented=vector['fragmented'], flood=vector['flood'], sleepy_origin=vector['sleepy_origin'],
                    security_version=vector['security_version'], security_flags=vector['security_flags'],
                    tag=bytes.fromhex(vector['tag']))


class GoldenVectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vectors = json.loads(VECTORS.read_text(encoding='utf-8'))['vectors']

    def test_vectors_present(self):
        self.assertGreaterEqual(len(self.vectors), 12)

    def test_encode_matches_firmware_bytes(self):
        for vector in self.vectors:
            with self.subTest(vector['name']):
                self.assertEqual(rp.encode_frame(frame_from(vector)).hex(), vector['frame'])

    def test_decode_matches_firmware_fields(self):
        for vector in self.vectors:
            with self.subTest(vector['name']):
                self.assertEqual(rp.decode_frame(bytes.fromhex(vector['frame'])), frame_from(vector))

    def test_beacon_ack_and_command_helpers(self):
        by_name = {v['name']: rp.decode_frame(bytes.fromhex(v['frame'])) for v in self.vectors}
        beacon = rp.parse_beacon(by_name['beacon_gateway'])
        self.assertEqual((beacon.gateway, beacon.rank, beacon.parent, beacon.children), (1001, 0, 0, 3))
        self.assertTrue(beacon.utc_valid and beacon.accepting)
        self.assertTrue(rp.parse_beacon(by_name['beacon_withdrawal']).withdrawn)
        self.assertEqual(rp.parse_ack(by_name['ack_duplicate_fragment']), (rp.AckStatus.DUPLICATE, 1))
        self.assertEqual(rp.parse_ack(by_name['ack_accepted']), (rp.AckStatus.ACCEPTED, None))
        self.assertEqual(rp.command_lifetime_seconds(by_name['command_unicast']), 600)
        self.assertEqual(by_name['data_fragment_2_of_3'].fragment, (1, 3))
        self.assertTrue(by_name['data_sleepy_origin'].sleepy_origin and by_name['command_flood'].flood)


class RejectionTests(unittest.TestCase):
    def setUp(self):
        vector = json.loads(VECTORS.read_text(encoding='utf-8'))['vectors'][0]
        self.frame = bytearray(bytes.fromhex(vector['frame']))

    def assertRejected(self, mutate):
        data = bytearray(self.frame)
        mutate(data)
        with self.assertRaises(rp.FrameError):
            rp.decode_frame(bytes(data))

    def test_rejections_match_firmware(self):
        self.assertRejected(lambda d: d.__setitem__(0, 0x40 | (d[0] & 0x0F)))
        self.assertRejected(lambda d: d.__setitem__(2, d[2] | 0x04))
        self.assertRejected(lambda d: d.__setitem__(12, d[12] | 0x40))
        self.assertRejected(lambda d: d.__setitem__(13, 224))
        self.assertRejected(lambda d: d.__setitem__(20, d[20] ^ 0x01))

    def test_encrypted_ack_refused(self):
        with self.assertRaises(rp.FrameError):
            rp.encode_frame(rp.Frame(rp.MessageType.ACK, 7, 1, 2, 1, 2, 3, 0, b'\x00', security_version=1,
                                     security_flags=1))

    def test_crc8_check_value(self):
        self.assertEqual(rp.crc8(b'123456789'), 0xF4)


class ParserTests(unittest.TestCase):
    def test_stream_with_garbage(self):
        vectors = json.loads(VECTORS.read_text(encoding='utf-8'))['vectors']
        a, b = bytes.fromhex(vectors[0]['frame']), bytes.fromhex(vectors[7]['frame'])
        parser = rp.FrameParser()
        frames = parser.feed(b'\x00\x57\xff\x55\x12' + a + b + b'\x5a')
        self.assertEqual(frames, [a, b])


if __name__ == '__main__':
    unittest.main()
