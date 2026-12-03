"""Tests for bench_log.py: line parsing, the capture analysis, and capture with fake serial ports.

Run: python -m unittest discover -s tools/routing_bench -p "test_*.py"
"""
import io
import sys
import tempfile
import threading
import time
import unittest
from argparse import Namespace
from datetime import datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench_log  # noqa: E402

T0 = datetime(2026, 12, 2, 10, 0, 0).timestamp()


def line(seconds, label, text, marker='|'):
    return f'{bench_log.stamp(T0 + seconds)} {label} {marker} {text}\n'


def dev(tick, text, level='INFO', module='LORA'):
    return f'[tick_ms={tick}][{level}][{module}] {text}'


class ParseTests(unittest.TestCase):
    def test_prefixed_event(self):
        event, fields, tick, level = bench_log.parse_device_text(
            dev(1234, 'route_rx origin=11 seq=3 type=5 via=21 hops_left=5'))
        self.assertEqual(event, 'route_rx')
        self.assertEqual(fields, {'origin': '11', 'seq': '3', 'type': '5', 'via': '21', 'hops_left': '5'})
        self.assertEqual((tick, level), (1234, 'INFO'))

    def test_unprefixed_bench_filter_line(self):
        event, fields, tick, _ = bench_log.parse_device_text('route_bench_filter ignore=1,22 ignored=4 saved=1')
        self.assertEqual((event, fields['ignore'], tick), ('route_bench_filter', '1,22', None))

    def test_prose_is_not_an_event(self):
        self.assertIsNone(bench_log.parse_device_text(dev(5, 'Gateway alive; waiting for LoRa frames'))[0])
        self.assertIsNone(bench_log.parse_device_text('AS32 runtime readback at UART 9600: C0 00 00 1B 17 40')[0])

    def test_stamp_round_trip(self):
        ts = T0 + 12.345
        self.assertAlmostEqual(bench_log.parse_stamp(bench_log.stamp(ts)), ts, places=3)

    def test_percentile_nearest_rank(self):
        self.assertEqual(bench_log.percentile([5, 1, 4, 2, 3], 50), 3)
        self.assertEqual(bench_log.percentile(list(range(1, 101)), 95), 95)
        self.assertIsNone(bench_log.percentile([], 50))


def synthetic_capture():
    """A short bench: G1 gateway, R1 router 21, S1 sensor 11 (2 hops), S3 sleeping sensor 13."""
    rows = [
        line(0, '--', 'capture started: G1=COM7 R1=COM5 S1=COM6 S3=COM8'),
        line(1, 'G1', dev(100, 'route_start role=gateway address=1 network=71 air_bps=4800 hop_limit=6 beacon_s=90 '
                               'sleepy=0 warm=0 parent=0')),
        line(2, 'R1', dev(100, 'route_start role=router address=21 network=71 air_bps=4800 hop_limit=6 beacon_s=90 '
                               'sleepy=0 warm=0 parent=0')),
        line(3, 'S1', dev(100, 'route_start role=sensor address=11 network=71 air_bps=4800 hop_limit=6 beacon_s=90 '
                               'sleepy=0 warm=0 parent=0')),
        line(4, 'S1', 'route_bench_filter ignore=1 ignored=0 bench_build=1'),
        line(5, 'S3', dev(50, 'route_start role=sensor address=13 network=71 air_bps=4800 hop_limit=6 beacon_s=90 '
                              'sleepy=1 warm=0 parent=0')),
        line(60, 'S1', dev(57000, 'route_parent parent=21 rank=2')),
        # S1 reading 1: 2 hops (hops_left 5), 1.5 s.
        line(100, 'S1', dev(97000, 'status_tx node=11 bytes=65 stage=lora_transport_accepted server_receipt=unconfirmed')),
        line(101.5, 'G1', dev(100600, 'route_rx origin=11 seq=0 type=5 via=21 hops_left=5')),
        # R1's own reading: 1 hop, 0.4 s.
        line(130, 'R1', dev(128000, 'status_tx node=21 bytes=65 stage=lora_transport_accepted')),
        line(130.4, 'G1', dev(129500, 'route_rx origin=21 seq=0 type=5 via=21 hops_left=6')),
        # S1 reading 2 is lost; reading 3 arrives and must pair with its own status_tx (1.0 s), twice (duplicate).
        line(160, 'S1', dev(157000, 'status_tx node=11 bytes=65 stage=lora_transport_accepted')),
        line(220, 'S1', dev(217000, 'status_tx node=11 bytes=65 stage=lora_transport_accepted')),
        line(221, 'G1', dev(220000, 'route_rx origin=11 seq=2 type=5 via=21 hops_left=5')),
        line(222, 'G1', dev(221000, 'route_rx origin=11 seq=2 type=5 via=21 hops_left=5')),
        # Commands: one answered (2.5 s), one never answered.
        line(250, 'S1', 'ignore 1', marker='>'),
        line(300, 'G1', dev(299000, 'route_cmd_queued target=11 request=77 bytes=12 result=1')),
        line(302.5, 'G1', dev(301500, 'reply_rx request=77 command=STRAN(2) source=11 result=OK bytes=9 transport=LoRa '
                                      'flash=0 history=0')),
        line(310, 'G1', dev(309000, 'route_cmd_queued target=12 request=78 bytes=12 result=1')),
        # Sleeping node: warm wake, report 3 s later.
        line(400, 'S3', dev(40, 'route_start role=sensor address=13 network=71 air_bps=4800 hop_limit=6 beacon_s=90 '
                                'sleepy=1 warm=1 parent=21')),
        line(401, 'S3', dev(1000, 'status_tx node=13 bytes=65 stage=lora_transport_accepted')),
        line(403, 'G1', dev(402000, 'route_rx origin=13 seq=5 type=5 via=21 hops_left=5')),
        # Faults and counters.
        line(420, '--', 'MARK R1 off'),
        line(430, 'S1', dev(427000, 'route_parent_lost parent=21', level='WARN')),
        line(431, 'S1', dev(428000, 'route_drop origin=11 seq=9 type=5 peer=21 reason=5', level='WARN')),
        line(432, 'R1', dev(429000, 'route_expired origin=1 seq=4 type=2', level='WARN')),
        line(440, 'G1', dev(439000, 'outbox_stored source=11 bytes=80 pending=1')),
        line(441, 'G1', dev(440000, 'outbox_published source=11 sequence=3 left=0')),
        line(442, 'G1', dev(441000, 'route_delivery_dropped origin=11 bytes=10 reason=busy', level='WARN')),
        line(450, 'R1', dev(449000, 'route_stats parent=1 rank=1 neighbours=2 queue=0 sent=40 rx=50 retries=3 '
                                    'forwarded=12 delivered=0 drops=0/0/0 parent_changes=1 traffic_lost=0')),
        # S1 resets: its tick restarts and it logs route_start again.
        line(500, 'S1', dev(120, 'route_start role=sensor address=11 network=71 air_bps=4800 hop_limit=6 beacon_s=90 '
                                 'sleepy=0 warm=0 parent=0')),
        # In flight at the end: not counted as lost.
        line(560, 'S1', dev(60000, 'status_tx node=11 bytes=65 stage=lora_transport_accepted')),
        line(580, '--', 'capture stopped after 40 lines'),
    ]
    return ''.join(rows)


class AnalyzeTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        (Path(self.tmp.name) / 'combined.log').write_text(synthetic_capture(), encoding='utf-8')
        self.report = bench_log.analyze(Path(self.tmp.name))

    def test_devices_roles_resets_and_filter(self):
        d = self.report['devices']
        self.assertEqual(d['G1']['role'], 'gateway')
        self.assertEqual((d['S1']['address'], d['S1']['boots'], d['S1']['resets'], d['S1']['filter']), (11, 2, 1, '1'))
        self.assertEqual((d['S3']['sleepy'], d['S3']['boots'], d['S3']['resets']), (1, 2, 0))  # a wake is no fault
        self.assertEqual(self.report['minutes'], 9.7)

    def test_delivery_counts_losses_and_duplicates(self):
        s1 = self.report['delivery'][11]
        self.assertEqual((s1['sent'], s1['delivered'], s1['lost'], s1['in_flight_excluded'], s1['duplicates']),
                         (3, 2, 1, 1, 1))
        self.assertAlmostEqual(s1['ratio'], 0.6667, places=4)
        self.assertEqual(self.report['delivery'][21]['delivered'], 1)

    def test_latency_pairs_each_reading_with_its_own_send(self):
        by_hops = self.report['latency_by_hops']
        self.assertEqual(by_hops['1']['count'], 1)
        self.assertAlmostEqual(by_hops['1']['max_s'], 0.4, places=3)
        self.assertEqual(by_hops['2']['count'], 3)  # S1 x2, S3 x1
        s1 = self.report['delivery'][11]['latency']
        self.assertEqual(s1['count'], 2)
        self.assertAlmostEqual(s1['p50_s'], 1.0, places=3)  # reading 3 paired with its own send, not the lost one
        self.assertAlmostEqual(s1['max_s'], 1.5, places=3)

    def test_commands(self):
        c = self.report['commands']
        self.assertEqual((c['sent'], c['replies']), (2, 1))
        self.assertAlmostEqual(c['round_trip']['max_s'], 2.5, places=3)
        self.assertEqual([u['request'] for u in c['unanswered']], ['78'])
        self.assertEqual(c['details'][0]['command'], 'STRAN(2)')

    def test_sleeping_node_wakes(self):
        s3 = self.report['sleeping_nodes']['S3']
        self.assertEqual((s3['warm'], s3['cold']), (1, 1))
        self.assertEqual(s3['report_after_wake']['count'], 1)
        self.assertAlmostEqual(s3['report_after_wake']['max_s'], 3.0, places=3)

    def test_routing_events_failures_and_outbox(self):
        r = self.report
        self.assertEqual([(p['board'], p['parent'], p['rank']) for p in r['parent_changes']], [('S1', 21, 2)])
        self.assertEqual(r['parent_lost'][0]['parent'], 21)
        self.assertEqual(r['drops'], [{'board': 'S1', 'reason': 'loop', 'count': 1}])
        self.assertEqual(r['expired'], [{'board': 'R1', 'type': 'CMD', 'count': 1}])
        self.assertEqual([f['event'] for f in r['failures']], ['route_delivery_dropped'])
        self.assertEqual(r['outbox']['G1'], {'stored': 1, 'published': 1, 'store_failed': 0, 'last_pending': 0})
        self.assertEqual(r['last_route_stats']['R1']['retries'], '3')
        self.assertEqual(r['marks'], [{'time': bench_log.stamp(T0 + 420), 'note': 'R1 off'}])
        self.assertEqual(r['sent'][0]['text'], 'ignore 1')

    def test_render_and_json_cli(self):
        text = bench_log.render(self.report)
        for expected in ('Uplink STATUS delivery', 'Uplink latency by hop count', 'no reply: request 78',
                         'Sleeping nodes', 'S1: parent 21, rank 2', 'route_drop (loop)', 'Gateway flash outbox'):
            self.assertIn(expected, text)
        out = Path(self.tmp.name) / 'report.json'
        stdout = io.StringIO()
        old, sys.stdout = sys.stdout, stdout
        try:
            self.assertEqual(bench_log.main(['analyze', self.tmp.name, '--json', str(out)]), 0)
        finally:
            sys.stdout = old
        self.assertIn('WIOT routing bench report', stdout.getvalue())
        self.assertTrue(out.exists())

    def test_empty_capture(self):
        empty = Path(self.tmp.name) / 'empty'
        empty.mkdir()
        (empty / 'combined.log').write_text('', encoding='utf-8')
        report = bench_log.analyze(empty)
        self.assertEqual((report['devices'], report['delivery'], report['minutes']), ({}, {}, 0.0))
        bench_log.render(report)


class FakePort:
    """Serves byte chunks like a USB-UART adapter (read timeout 0.2 s in the real tool)."""

    def __init__(self, chunks):
        self.chunks = list(chunks)
        self.written = bytearray()
        self.closed = False

    @property
    def in_waiting(self):
        return len(self.chunks[0]) if self.chunks else 0

    def read(self, n):
        if self.chunks:
            return self.chunks.pop(0)
        time.sleep(0.02)
        return b''

    def write(self, data):
        self.written.extend(data)

    def close(self):
        self.closed = True


class SlowInput:
    """Typed lines, then the input stays open (like a person at the keyboard)."""

    def __init__(self, lines):
        self.lines = lines

    def __iter__(self):
        for text in self.lines:
            time.sleep(0.15)
            yield text
        while True:
            time.sleep(10)
            yield ''


class CaptureTests(unittest.TestCase):
    def test_capture_stamps_lines_reassembles_chunks_sends_and_reopens(self):
        s1 = FakePort([b'[tick_ms=1][INFO][LORA] route_start role=sensor address=11\r\n',
                       b'[tick_ms=2][INFO][APP] status_tx no', b'de=11 bytes=65\r\n', b'\r\n'])
        g1 = FakePort([b'[tick_ms=5][INFO][LORA] route_rx origin=11 seq=0 type=5 via=11 hops_left=6\n'])
        calls = {'G1': 0}

        def opener(device, baud):
            self.assertEqual(baud, 115200)
            if device == 'COM7':
                calls['G1'] += 1
                if calls['G1'] == 1:
                    raise OSError('adapter not ready')  # the reader must retry
                return g1
            return s1

        with tempfile.TemporaryDirectory() as tmp:
            args = Namespace(port=['S1=COM6', 'G1=COM7'], baud=115200, out=tmp, duration=1.5, quiet=True, show=None)
            stdout = io.StringIO()
            old, sys.stdout = sys.stdout, stdout
            try:
                out = bench_log.capture(args, opener=opener, retry_s=0.1,
                                        stdin=SlowInput(['S1 ignore 1\n', 'mark start\n', 'nobody hello\n',
                                                         'all ignore none\n']))
            finally:
                sys.stdout = old
            combined = (Path(out) / 'combined.log').read_text(encoding='utf-8')
            s1_log = (Path(out) / 'S1.log').read_text(encoding='utf-8')

        self.assertIn('S1 | [tick_ms=2][INFO][APP] status_tx node=11 bytes=65', combined)  # chunks joined
        self.assertIn('G1 | [tick_ms=5][INFO][LORA] route_rx origin=11', combined)
        self.assertIn('G1 port error on COM7: adapter not ready; retrying every 0.1 s', combined)
        self.assertIn('G1 opened COM7 at 115200', combined)
        self.assertIn('S1 > ignore 1', combined)
        self.assertIn('-- | MARK start', combined)
        self.assertIn('S1 > ignore none', combined)
        self.assertIn('G1 > ignore none', combined)
        self.assertIn('with a label of S1, G1', stdout.getvalue())  # help for an unknown label
        self.assertEqual(s1.written, b'ignore 1\r\nignore none\r\n')
        self.assertEqual(g1.written, b'ignore none\r\n')
        self.assertTrue(s1.closed and g1.closed)
        self.assertNotIn('S1 | \n', combined)  # empty lines are skipped
        self.assertNotIn('MARK', s1_log)  # per-board files hold that board's lines only
        for row in combined.splitlines():
            self.assertRegex(row, bench_log.LINE_RE)

    def test_quit_stops_and_bad_ports_are_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = Namespace(port=['S1=COM6'], baud=115200, out=tmp, duration=30, quiet=True, show=None)
            stdout = io.StringIO()
            old, sys.stdout = sys.stdout, stdout
            started = time.monotonic()
            try:
                bench_log.capture(args, opener=lambda d, b: FakePort([]), stdin=iter(['quit\n']))
            finally:
                sys.stdout = old
            self.assertLess(time.monotonic() - started, 10)
        for bad in (['S1'], ['=COM6'], ['S1=COM6', 'S1=COM7'], ['all=COM3'], ['S-1=COM3'], []):
            with self.assertRaises(ValueError):
                bench_log.parse_ports(bad)


if __name__ == '__main__':
    unittest.main()
