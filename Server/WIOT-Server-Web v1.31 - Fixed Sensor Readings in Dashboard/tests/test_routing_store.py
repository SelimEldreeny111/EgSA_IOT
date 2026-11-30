"""Routing tab data path: routing_store.py, the gateway topics in server_web.py and the APIs.

Temporary databases only; no broker, no network and no real configuration.
"""
import importlib
import json
import logging
import os
from pathlib import Path
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

SERVER = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SERVER))
import messages_pb2
from routing_store import RoutingStore, TOPOLOGY_STALE_S

VECTORS = SERVER.parents[1] / 'Node' / 'IoT_Node_Encrypted' / 'tests' / 'routing' / 'report_vectors.json'
C, R, GW = 'Company_1', 'Region_1', 7


class Clock:
    def __init__(self, now=1_800_000_000):
        self.now = now

    def __call__(self):
        return self.now


def routing(role=1, parent=GW, rank=1, **counters):
    node = messages_pb2.Routing_Node(role=role, parent=parent, rank=rank, gateway=GW)
    for name, value in counters.items():
        setattr(node, name, value)
    return node


def topology_pages(neighbours, routes, sequence=1, first=8, per_page=22):
    """Split like the firmware (RoutingReport.cpp): page 0 carries health, neighbours and 8 routes."""
    chunks = [routes[:first]] + [routes[i:i + per_page] for i in range(first, len(routes), per_page)]
    pages = []
    for index, chunk in enumerate(chunks):
        msg = messages_pb2.Gateway_Topology(gateway_id=GW, network_id=9, uptime_seconds=3600, sequence=sequence,
                                            page=index, pages=len(chunks), air_rate_bps=4800, hop_limit=6,
                                            beacon_interval_seconds=90, queue_depth=1, route_count=len(routes))
        if index == 0:
            msg.health.CopyFrom(routing(role=3, parent=0, rank=0, neighbours=len(neighbours)))
            for address, rank, parent in neighbours:
                msg.neighbours.add(address=address, rank=rank, parent=parent, active=True, heard_age_seconds=20,
                                   accepting=True)
        for origin, next_hop in chunk:
            msg.routes.add(origin=origin, next_hop=next_hop, direct=origin == next_hop, expires_in_seconds=1700)
        pages.append(msg)
    return pages


def traffic(records, lost=0, sequence=1):
    msg = messages_pb2.Gateway_Traffic(gateway_id=GW, uptime_ms=5000, batch_sequence=sequence, lost_records=lost)
    for r in records:
        msg.records.add(**r)
    return msg


def delivered(origin, sequence, via, hops_left=5, type_=1, age=0):
    return dict(age_ms=age, kind=7, type=type_, origin=origin, sequence=sequence, peer=via, value=hops_left, target=0)


class RoutingStoreTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.clock = Clock()
        self.store = RoutingStore(Path(self.temp.name) / 'routing.db', clock=self.clock)

    def tearDown(self):
        self.temp.cleanup()

    def device(self, snapshot, address):
        return next(d for d in snapshot['devices'] if d['address'] == address)

    def build_tree(self):
        """GW7 -> routers 101, 102 -> sensors 1..4 (2 per router)."""
        routes = [(101, 101), (102, 102), (1, 101), (2, 101), (3, 102), (4, 102)]
        for page in topology_pages([(101, 1, GW), (102, 1, GW)], routes):
            self.store.ingest_topology(C, R, GW, page)
        for router in (101, 102):
            self.store.ingest_status(C, R, router, routing(role=2, parent=GW, rank=1, children=2, frames_sent=40))
        for node, parent in ((1, 101), (2, 101), (3, 102), (4, 102)):
            self.store.ingest_status(C, R, node, routing(role=1, parent=parent, rank=2, frames_sent=10), battery=3.9)

    def test_topology_applies_only_complete_snapshots(self):
        routes = [(n, 101) for n in range(1, 40)]
        pages = topology_pages([(101, 1, GW)], routes)
        self.assertEqual(len(pages), 3)
        self.assertFalse(self.store.ingest_topology(C, R, GW, pages[0]))
        self.assertFalse(self.store.ingest_topology(C, R, GW, pages[2]))
        self.assertEqual(self.store.snapshot(C, R)['routes'], [])
        self.assertTrue(self.store.ingest_topology(C, R, GW, pages[1]))
        snap = self.store.snapshot(C, R)
        self.assertEqual(len(snap['routes']), 39)
        gateway = snap['gateways'][0]
        self.assertTrue(gateway['online'])
        self.assertEqual((gateway['air_rate'], gateway['hop_limit'], gateway['route_count']), (4800, 6, 39))
        self.assertEqual(gateway['health']['role'], 'gateway')
        # A new snapshot replaces the routes; it does not merge with the old ones.
        for page in topology_pages([(101, 1, GW)], [(5, 101)], sequence=2):
            self.store.ingest_topology(C, R, GW, page)
        self.assertEqual([r['origin'] for r in self.store.snapshot(C, R)['routes']], [5])

    def test_incomplete_snapshot_is_used_when_the_next_one_starts(self):
        pages = topology_pages([(101, 1, GW)], [(n, 101) for n in range(1, 40)], sequence=4)
        self.store.ingest_topology(C, R, GW, pages[0])
        nxt = topology_pages([(102, 1, GW)], [(n, 102) for n in range(1, 40)], sequence=5)
        self.store.ingest_topology(C, R, GW, nxt[0])
        snap = self.store.snapshot(C, R)
        self.assertEqual({r['origin'] for r in snap['routes']}, set(range(1, 9)))
        self.assertIn(101, {d['address'] for d in snap['devices']})

    def test_tree_links_states_and_kpis(self):
        self.build_tree()
        self.store.ingest_traffic(C, R, GW, traffic([delivered(1, 10, 101, hops_left=5),
                                                    delivered(3, 20, 102, hops_left=5),
                                                    delivered(101, 5, 101, hops_left=6, type_=5)]))
        snap = self.store.snapshot(C, R)
        parents = {(l['from'], l['to']) for l in snap['links'] if l['kind'] == 'parent'}
        self.assertEqual(parents, {(101, GW), (102, GW), (1, 101), (2, 101), (3, 102), (4, 102)})
        self.assertEqual(self.device(snap, 101)['role'], 'router')
        self.assertEqual(self.device(snap, GW)['role'], 'gateway')
        self.assertTrue(all(d['state'] == 'ok' for d in snap['devices']), [d['state'] for d in snap['devices']])
        k = snap['kpis']
        self.assertEqual((k['nodes_total'], k['nodes_online'], k['routers'], k['gateways_online']), (6, 6, 2, 1))
        self.assertEqual(self.device(snap, 1)['last_hops'], 2)
        self.assertEqual(self.device(snap, 101)['last_hops'], 1)
        self.assertEqual(k['delivered_last_hour'], 3)
        self.assertEqual(snap['alarms'], [])

    def test_sequence_accounting_loss_late_duplicate_and_reboot_jump(self):
        self.build_tree()
        for seq in (10, 11, 14):
            self.store.ingest_traffic(C, R, GW, traffic([delivered(1, seq, 101)]))
        d = self.device(self.store.snapshot(C, R), 1)
        self.assertEqual((d['delivered'], d['missing']), (3, 2))
        self.store.ingest_traffic(C, R, GW, traffic([delivered(1, 12, 101)]))        # late copy fills a gap
        self.store.ingest_traffic(C, R, GW, traffic([delivered(1, 14, 101)]))        # second gateway, same message
        self.store.ingest_traffic(C, R, GW, traffic([delivered(1, 600, 101)]))       # counter block after reboot
        self.store.ingest_traffic(C, R, GW, traffic([delivered(1, 601, 101)]))
        d = self.device(self.store.snapshot(C, R), 1)
        self.assertEqual((d['missing'], d['duplicates'], d['reboot_jumps']), (1, 1, 1))
        self.assertAlmostEqual(d['delivery_ratio'], d['delivered'] / (d['delivered'] + 1), places=4)
        # 16-bit wrap is a normal step, not a loss.
        self.store.ingest_traffic(C, R, GW, traffic([delivered(2, 65535, 101), delivered(2, 0, 101)]))
        self.assertEqual(self.device(self.store.snapshot(C, R), 2)['missing'], 0)

    def test_states_follow_the_clock_and_status(self):
        self.build_tree()
        self.clock.now += 600
        self.store.ingest_status(C, R, 1, routing(parent=101, rank=2, frames_sent=11))
        self.clock.now += 600
        self.store.ingest_status(C, R, 1, routing(parent=101, rank=2, frames_sent=12))
        self.assertEqual(round(self.device(self.store.snapshot(C, R), 1)['report_s']), 600)
        self.clock.now += 1000
        self.assertEqual(self.device(self.store.snapshot(C, R), 1)['state'], 'late')
        self.clock.now += 1200
        self.assertEqual(self.device(self.store.snapshot(C, R), 1)['state'], 'silent')
        self.store.ingest_status(C, R, 1, routing(parent=0, rank=255, frames_sent=13))
        self.assertEqual(self.device(self.store.snapshot(C, R), 1)['state'], 'orphaned')
        self.assertTrue(self.store.ingest_status(C, R, 1, routing(parent=102, rank=2, frames_sent=2)))  # reboot
        detail = self.store.node(C, R, 1)
        self.assertEqual(detail['device']['state'], 'rebooted')
        self.assertEqual([h['parent'] for h in detail['parent_history']][:3], [102, 0, 101])

    def test_alarms_raise_and_clear(self):
        self.build_tree()
        self.store.ingest_status(C, R, 101, routing(role=2, parent=GW, rank=1, children=25, frames_sent=41))
        self.store.ingest_status(C, R, 2, routing(parent=101, rank=2, frames_sent=11), battery=3.1)
        raised, _ = self.store.evaluate(C, R)
        self.assertEqual({(a['address'], a['kind']) for a in raised}, {(101, 'router_overloaded'), (2, 'low_battery')})
        self.clock.now += TOPOLOGY_STALE_S + 3600
        raised, _ = self.store.evaluate(C, R)
        kinds = {(a['address'], a['kind']) for a in raised}
        self.assertIn((GW, 'gateway_offline'), kinds)
        self.assertIn((3, 'silent'), kinds)
        self.store.ingest_status(C, R, 3, routing(parent=102, rank=2, frames_sent=11), battery=3.9)
        _, cleared = self.store.evaluate(C, R)
        self.assertIn({'address': 3, 'kind': 'silent'}, cleared)
        self.assertNotIn((3, 'silent'), {(a['address'], a['kind']) for a in self.store.snapshot(C, R)['alarms']})

    def test_validation_fails_closed(self):
        page = topology_pages([(101, 1, GW)], [(1, 101)])[0]
        with self.assertRaises(ValueError):
            self.store.ingest_topology(C, R, 8, page)                    # topic and payload disagree
        bad = messages_pb2.Gateway_Topology(); bad.CopyFrom(page); bad.page = 3
        with self.assertRaises(ValueError):
            self.store.ingest_topology(C, R, GW, bad)
        bad.page = 0; bad.routes.add(origin=1023, next_hop=101)
        with self.assertRaises(ValueError):
            self.store.ingest_topology(C, R, GW, bad)
        for record in (dict(kind=21, origin=1), dict(kind=7, origin=0), dict(kind=7, origin=1, reason=9),
                       dict(kind=7, origin=1, peer=2000)):
            with self.subTest(record=record), self.assertRaises(ValueError):
                self.store.ingest_traffic(C, R, GW, traffic([record]))
        with self.assertRaises(ValueError):
            self.store.ingest_status(C, R, 1, routing(role=3))
        with self.assertRaises(ValueError):
            self.store.ingest_status(C, R, 1, routing(role=9))
        snap = self.store.snapshot(C, R)
        self.assertEqual((snap['devices'], snap['routes']), ([], []))
        self.assertEqual(self.store.traffic(C, R), [])

    def test_tenants_and_regions_are_isolated(self):
        self.build_tree()
        self.store.ingest_traffic(C, R, GW, traffic([delivered(1, 1, 101)]))
        for company, region in (('Company_2', R), (C, 'Region_2')):
            snap = self.store.snapshot(company, region)
            self.assertEqual((snap['devices'], snap['links'], snap['gateways']), ([], [], []))
            self.assertEqual(self.store.traffic(company, region), [])
            self.assertIsNone(self.store.node(company, region, 1))

    def test_traffic_query_order_filter_and_target(self):
        self.build_tree()
        records = [delivered(1, n, 101, age=1000 - n) for n in range(5)]
        records.append(dict(age_ms=0, kind=0, type=2, origin=GW, sequence=9, peer=101, value=1, target=2))
        self.store.ingest_traffic(C, R, GW, traffic(records))
        rows = self.store.traffic(C, R)
        self.assertEqual([r['sequence'] for r in rows], [0, 1, 2, 3, 4, 9])
        self.assertEqual(rows[-1]['type_name'], 'CMD')
        self.assertEqual(rows[-1]['target'], 2)
        self.assertEqual([r['sequence'] for r in self.store.traffic(C, R, address=2)], [9])
        self.assertEqual(len(self.store.traffic(C, R, limit=2)), 2)


    def two_gateways(self, at=None):
        """GW7 and GW8 both online; GW7 holds the reverse route of sensor 1."""
        if at is not None:
            self.clock.now = at
        for page in topology_pages([(101, 1, GW)], [(101, 101), (1, 101)], sequence=self.clock.now % 100000):
            self.store.ingest_topology(C, R, GW, page)
        other = messages_pb2.Gateway_Topology(gateway_id=8, network_id=9, sequence=self.clock.now % 100000,
                                              page=0, pages=1, air_rate_bps=4800, hop_limit=6, route_count=0)
        self.store.ingest_topology(C, R, 8, other)

    def test_command_gateway_prefers_the_gateway_that_last_heard_the_node(self):
        self.two_gateways()
        self.store.ingest_status(C, R, 1, routing(parent=101, rank=2, frames_sent=4))
        msg = messages_pb2.Gateway_Traffic(gateway_id=8)
        msg.records.add(**delivered(1, 5, 101))
        self.store.ingest_traffic(C, R, 8, msg)
        self.assertEqual(self.store.command_gateway(C, R, 1), (8, 'last heard'))
        # 31 minutes later the delivery is stale: the gateway with a live reverse route wins.
        self.two_gateways(at=self.clock.now + 31 * 60)
        self.assertEqual(self.store.command_gateway(C, R, 1), (GW, 'reverse route'))
        # GW7 goes silent: its route is not used; GW8 floods a bounded copy.
        self.clock.now += TOPOLOGY_STALE_S + 60
        other = messages_pb2.Gateway_Topology(gateway_id=8, network_id=9, sequence=99, page=0, pages=1, hop_limit=6)
        self.store.ingest_topology(C, R, 8, other)
        self.assertEqual(self.store.command_gateway(C, R, 1), (8, 'fallback flood'))
        # Every gateway silent: the last one that heard the node is still the best guess.
        self.clock.now += TOPOLOGY_STALE_S + 60
        self.assertEqual(self.store.command_gateway(C, R, 1), (8, 'offline gateway'))
        self.assertEqual(self.store.broadcast_gateways(C, R), [GW, 8])

    def test_command_gateway_uses_the_node_status_without_traffic(self):
        self.two_gateways()
        status = routing(parent=101, rank=2, frames_sent=4)
        status.gateway = 8
        self.store.ingest_status(C, R, 55, status)
        self.assertEqual(self.store.command_gateway(C, R, 55), (8, 'node status'))
        self.assertEqual(self.store.command_gateway(C, R, 77), (None, 'not a routed device'))
        self.assertEqual(self.store.command_gateway(C, R, GW), (None, 'not a routed device'))
        self.assertEqual(self.store.command_gateway('Company_2', R, 55), (None, 'not a routed device'))


    def test_presence_last_will_and_heartbeat_health(self):
        self.build_tree()
        heartbeat = messages_pb2.Gateway_Status(gateway_id=GW, uptime_seconds=10, heartbeat_sequence=1)
        heartbeat.routing.CopyFrom(routing(role=3, parent=0, rank=0, neighbours=2, frames_sent=77))
        self.store.ingest_gateway_status(C, R, GW, heartbeat)
        gateway = self.store.snapshot(C, R)['gateways'][0]
        self.assertEqual((gateway['health']['frames_sent'], gateway['online']), (77, True))
        self.clock.now += 5
        self.assertEqual(self.store.ingest_presence(C, R, GW, b'offline'), 'offline')   # the broker's Last Will
        snap = self.store.snapshot(C, R)
        self.assertFalse(snap['gateways'][0]['online'])
        self.assertIn({'address': GW, 'kind': 'gateway_offline', 'detail': 'MQTT connection lost (Last Will)',
                       'raised': self.clock.now}, snap['alarms'])
        self.clock.now += 60
        self.store.ingest_presence(C, R, GW, b'online')                                  # reconnected
        snap = self.store.snapshot(C, R)
        self.assertTrue(snap['gateways'][0]['online'])
        self.assertNotIn('gateway_offline', [a['kind'] for a in snap['alarms']])
        with self.assertRaises(ValueError):
            self.store.ingest_presence(C, R, GW, b'maybe')


class FirmwareEncodingTests(unittest.TestCase):
    """The bytes nanopb produces in the firmware (report_test.cpp --write) decode on the server."""

    @classmethod
    def setUpClass(cls):
        cls.v = {k: bytes.fromhex(v) for k, v in json.loads(VECTORS.read_text(encoding='utf-8'))['vectors'].items()}

    def test_topology_pages(self):
        page0 = messages_pb2.Gateway_Topology.FromString(self.v['topology_page0'])
        page1 = messages_pb2.Gateway_Topology.FromString(self.v['topology_page1'])
        self.assertEqual((page0.gateway_id, page0.network_id, page0.sequence, page0.page), (GW, 9, 41, 0))
        self.assertEqual((page0.air_rate_bps, page0.hop_limit, page0.beacon_interval_seconds), (4800, 6, 90))
        self.assertEqual(page0.health.role, 3)
        self.assertEqual(len(page0.neighbours), 6)
        self.assertEqual(len(page0.routes), 8)
        self.assertEqual((page1.page, len(page1.health.ListFields()), len(page1.neighbours)), (1, 0, 0))
        self.assertEqual(page1.pages, page0.pages)

    def test_traffic_and_status(self):
        batch = messages_pb2.Gateway_Traffic.FromString(self.v['traffic_batch1'])
        self.assertEqual((batch.gateway_id, batch.batch_sequence, batch.uptime_ms, batch.lost_records),
                         (GW, 1, 123456789012, 0xFFFFFFFF))
        first = batch.records[0]
        self.assertEqual((first.origin, first.sequence, first.peer, first.value, first.reason, first.target),
                         (1022, 65535, 1022, 255, 7, 1023))
        status = messages_pb2.Status_Message.FromString(self.v['status_routing'])
        self.assertEqual((status.node_id, status.routing.role, status.routing.parent, status.routing.rank),
                         (12, 2, GW, 1))

    def test_store_accepts_firmware_pages(self):
        with tempfile.TemporaryDirectory() as temp:
            store = RoutingStore(Path(temp) / 'routing.db')
            pages = [messages_pb2.Gateway_Topology.FromString(self.v[k]) for k in ('topology_page0', 'topology_page1')]
            for page in pages:
                store.ingest_topology(C, R, GW, page)
            snap = store.snapshot(C, R)
            # Two of the three pages: applied once the next snapshot starts, or listed as neighbours now.
            self.assertEqual(len([l for l in snap['links'] if l['kind'] == 'parent']) + len(snap['routes']), 0)
            next_page = messages_pb2.Gateway_Topology(); next_page.CopyFrom(pages[0]); next_page.sequence = 42
            store.ingest_topology(C, R, GW, next_page)
            self.assertEqual(len(store.snapshot(C, R)['routes']), 8 + 22)


class RoutingServerTests(unittest.TestCase):
    """The MQTT path, Socket.IO rooms and the three /api/routing endpoints of server_web.py."""

    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.old_cwd = os.getcwd()
        os.chdir(cls.temp.name)
        cls.env = patch.dict(os.environ, {name: 'isolated-routing-fixture' for name in (
            'WIOT_ADMIN_PASSWORD', 'WIOT_SUPERVISOR_PASSWORD', 'WIOT_MONITOR_PASSWORD', 'WIOT_FLASK_SECRET_KEY')})
        cls.env.start()
        cls.server = importlib.import_module('server_web')
        for handler in logging.getLogger().handlers[:]:
            handler.close()
            logging.getLogger().removeHandler(handler)
        logging.basicConfig(filename='system.log', level=logging.INFO)
        cls.server.MAIN_DB_FILE = str(Path(cls.temp.name) / 'iot_data.db')
        cls.server.MESSAGE_DB_DIR = str(Path(cls.temp.name) / 'messages_dbs')
        cls.server._initialized_company_dbs.clear()
        cls.server.init_db()

    @classmethod
    def tearDownClass(cls):
        cls.server._routing_store = None   # never leave the module pointing into a deleted folder
        logging.shutdown()
        os.chdir(cls.old_cwd)
        cls.env.stop()
        cls.temp.cleanup()

    def setUp(self):
        self.server._routing_store = RoutingStore(Path(self.temp.name) / f'routing-{self._testMethodName}.db')

    def tearDown(self):
        self.server._routing_store = None

    def test_sites_without_routing_keep_legacy_topics_and_create_no_database(self):
        self.server._routing_store = None
        missing = str(Path(self.temp.name) / 'never-created.db')
        with patch.object(self.server, 'ROUTING_DB_FILE', missing):
            self.assertEqual(self.server.command_targets(C, R, 3, False), [(f'wiot/{C}/{R}/3/cmd', True)])
            self.assertEqual(self.server.command_targets(C, R, 0, True), [(f'wiot/{C}/{R}/broadcast', True)])
            self.assertFalse(Path(missing).exists())

    def client(self, company=C, username='tenant_admin', role='admin'):
        client = self.server.app.test_client()
        with client.session_transaction() as session:
            session.update(company=company, username=username, role=role)
        return client

    def publish(self, topic, message):
        self.server.on_mqtt_plaintext(topic, message.SerializeToString())

    def feed_network(self, company=C):
        prefix = f'wiot/{company}/{R}'
        for page in topology_pages([(101, 1, GW)], [(101, 101), (1, 101)]):
            self.publish(f'{prefix}/gateway/{GW}/topology', page)
        status = messages_pb2.Status_Message(node_id=1, timestamp=1_700_000_000, battery_voltage=3.8)
        status.routing.CopyFrom(routing(parent=101, rank=2, frames_sent=5))
        self.publish(f'{prefix}/1/status', status)
        self.publish(f'{prefix}/gateway/{GW}/traffic', traffic([delivered(1, 3, 101)]))
        heartbeat = messages_pb2.Gateway_Status(gateway_id=GW, uptime_seconds=99, heartbeat_sequence=4,
                                                uplink_transport=1)
        self.publish(f'{prefix}/gateway/{GW}/status', heartbeat)

    def test_mqtt_ingest_and_network_api(self):
        self.feed_network()
        body = self.client().get('/api/routing/network?region=Region_1').get_json()
        self.assertEqual({d['address'] for d in body['devices']}, {GW, 101, 1})
        self.assertIn({'from': 1, 'to': 101, 'kind': 'parent'}, body['links'])
        gateway = body['gateways'][0]
        self.assertEqual((gateway['heartbeat']['transport'], gateway['heartbeat']['sequence']), ('Wi-Fi', 4))
        self.assertEqual(body['kpis']['delivered_last_hour'], 1)
        records = self.client().get('/api/routing/traffic?region=Region_1').get_json()['records']
        self.assertEqual([(r['origin'], r['kind_name']) for r in records], [(1, 'delivered')])
        node = self.client().get('/api/routing/node/1?region=Region_1').get_json()
        self.assertEqual((node['device']['role'], node['device']['parent']), ('sensor', 101))
        self.assertEqual(self.client().get('/api/routing/node/999?region=Region_1').status_code, 404)

    def test_tenant_scoping(self):
        self.feed_network(company='Company_2')
        mine = self.client(company=C).get('/api/routing/network?company=Company_2&region=Region_1').get_json()
        self.assertEqual(mine['company'], C)
        self.assertEqual(mine['devices'], [])
        supervisor = self.client(username='EgSA_Supervisor').get(
            '/api/routing/network?company=Company_2&region=Region_1').get_json()
        self.assertEqual(len(supervisor['devices']), 3)
        self.assertEqual(self.client().get('/api/routing/network?region=../x').status_code, 400)
        self.assertEqual(self.server.app.test_client().get('/api/routing/network').status_code, 302)

    def test_live_events_reach_only_the_owner_and_the_supervisor(self):
        own = self.server.socketio.test_client(self.server.app, flask_test_client=self.client(company=C))
        other = self.server.socketio.test_client(self.server.app, flask_test_client=self.client(company='Company_2'))
        supervisor = self.server.socketio.test_client(self.server.app,
                                                      flask_test_client=self.client(username='EgSA_Supervisor'))
        try:
            self.feed_network()
            names = lambda c: [m['name'] for m in c.get_received()]
            own_events = own.get_received()
            self.assertIn('routing_traffic', [m['name'] for m in own_events])
            self.assertIn('routing_update', [m['name'] for m in own_events])
            traffic_event = next(m for m in own_events if m['name'] == 'routing_traffic')['args'][0]
            self.assertEqual((traffic_event['records'][0]['hops'], traffic_event['gateway']), (2, GW))
            self.assertNotIn('routing_traffic', names(other))
            self.assertIn('routing_traffic', names(supervisor))
        finally:
            own.disconnect(); other.disconnect(); supervisor.disconnect()

    def test_commands_take_the_chosen_gateway_topic(self):
        self.feed_network()
        prefix = f'wiot/{C}/{R}'
        self.assertEqual(self.server.command_targets(C, R, 1, False), [(f'{prefix}/gateway/{GW}/cmd/1', True)])
        self.assertEqual(self.server.command_targets(C, R, 42, False), [(f'{prefix}/42/cmd', True)])
        self.assertEqual(self.server.command_targets(C, R, 5000, False), [(f'{prefix}/5000/cmd', True)])
        self.assertEqual(self.server.command_targets(C, R, 0, True),
                         [(f'{prefix}/broadcast', True), (f'{prefix}/gateway/{GW}/broadcast', False)])

        class FakeClient:
            def __init__(self):
                self.sent = []
            def is_connected(self):
                return True
            def publish_plaintext(self, topic, payload, on_complete=None):
                self.sent.append((topic, payload, on_complete))
                return {'mqtt_mid': len(self.sent)}

        class FakeJournal:
            def __init__(self):
                self.mids = []
            def record_transport_mid(self, request_id, attempt, mid):
                self.mids.append(mid)
            def publish_failed(self, *args):
                raise AssertionError('publish must not fail')

        client, journal = FakeClient(), FakeJournal()
        with patch.object(self.server, 'mqtt_client', client):
            item = dict(node_id=0, cmd_id=1, cmd_data=60, request_id=900, company=C, region=R, attempts=1,
                        broadcast=True, cmd_type='SRATE')
            self.server.publish_command_intent(item, journal)
            item.update(node_id=1, request_id=901, broadcast=False)
            self.server.publish_command_intent(item, journal)
        topics = [topic for topic, _, _ in client.sent]
        self.assertEqual(topics, [f'{prefix}/broadcast', f'{prefix}/gateway/{GW}/broadcast',
                                  f'{prefix}/gateway/{GW}/cmd/1'])
        self.assertEqual([callback is not None for _, _, callback in client.sent], [True, False, True])
        self.assertEqual(journal.mids, [1, 3], 'the journal follows the primary publication only')
        decoded = messages_pb2.CMD_Message.FromString(client.sent[2][1])
        self.assertEqual((decoded.node_id, decoded.request_id), (1, 901))

    def test_routed_command_echo_is_logged_like_a_legacy_command(self):
        supervisor = self.server.socketio.test_client(self.server.app,
                                                      flask_test_client=self.client(username='EgSA_Supervisor'))
        try:
            echo = messages_pb2.CMD_Message(node_id=1, cmd_id=1, cmd_data=60, request_id=7)
            self.server.on_mqtt_plaintext(f'wiot/{C}/{R}/gateway/{GW}/cmd/1', echo.SerializeToString())
            commands = [m['args'][0] for m in supervisor.get_received()
                        if m['name'] == 'iot_message' and m['args'][0].get('Type') == 'Command']
            self.assertEqual([(c['Node ID'], c['Region']) for c in commands], [(1, R)])
            # A payload for another node than the topic is rejected, as for legacy topics.
            wrong = messages_pb2.CMD_Message(node_id=2, cmd_id=1, cmd_data=60, request_id=8)
            self.server.on_mqtt_plaintext(f'wiot/{C}/{R}/gateway/{GW}/cmd/1', wrong.SerializeToString())
            self.assertFalse([m for m in supervisor.get_received() if m['name'] == 'iot_message'])
        finally:
            supervisor.disconnect()

    def test_presence_cmd_result_and_raw_mqtt_path(self):
        self.feed_network()
        self.server.on_gateway_presence(f'wiot/{C}/{R}/gateway/{GW}/presence', b'offline', True)
        body = self.client().get('/api/routing/network?region=Region_1').get_json()
        self.assertEqual((body['gateways'][0]['presence'], body['gateways'][0]['online']), ('offline', False))
        self.server.on_gateway_presence(f'wiot/{C}/{R}/gateway/{GW}/presence', b'<script>', False)  # dropped
        self.server.on_gateway_presence(f'wiot/{C}/{R}/gateway/{GW}/status', b'online', False)      # wrong kind
        self.assertEqual(self.server.routing_store().snapshot(C, R)['gateways'][0]['presence'], 'offline')
        # Routed command replies arrive on <node>/cmd_result and are read like /data.
        supervisor = self.server.socketio.test_client(self.server.app,
                                                      flask_test_client=self.client(username='EgSA_Supervisor'))
        try:
            reply = messages_pb2.Telemetry(node_id=1, timestamp=1_700_000_000, command_ack_request_id=55,
                                           command_ack_cmd_id=1, command_ack_success=True)
            self.server.on_mqtt_plaintext(f'wiot/{C}/{R}/1/cmd_result', reply.SerializeToString())
            telemetry = [m['args'][0] for m in supervisor.get_received()
                         if m['name'] == 'iot_message' and m['args'][0].get('Type') == 'Telemetry']
            self.assertEqual([(t['Node ID'], t['Command ACK Request ID']) for t in telemetry], [(1, 55)])
        finally:
            supervisor.disconnect()
        # The MQTT client hands presence over raw (it is not an encrypted frame).
        from mqtt_impl import MqttNodeClient
        seen, decrypted = [], []
        client = MqttNodeClient('localhost', 1883, bytes(16), 'test', [], on_plaintext=lambda t, p: decrypted.append(t),
                                on_presence=lambda t, p, r: seen.append((t, p, r)))
        msg = SimpleNamespace(topic=f'wiot/{C}/{R}/gateway/{GW}/presence', payload=b'offline', retain=True)
        client._on_message(None, None, msg)
        self.assertEqual((seen, decrypted), ([(msg.topic, b'offline', True)], []))

    def test_bad_gateway_messages_are_dropped_without_side_effects(self):
        prefix = f'wiot/{C}/{R}'
        self.server.on_mqtt_plaintext(f'{prefix}/gateway/{GW}/topology', b'\xff\xff\xff')
        self.publish(f'{prefix}/gateway/8/topology', topology_pages([(101, 1, GW)], [(1, 101)])[0])
        self.publish(f'{prefix}/gateway/{GW}/traffic', traffic([dict(kind=30, origin=1)]))
        self.server.on_mqtt_plaintext(f'{prefix}/gateway/{GW}/event', b'\x08\x07')
        self.assertEqual(self.server.routing_store().snapshot(C, R)['devices'], [])


if __name__ == '__main__':
    unittest.main()
