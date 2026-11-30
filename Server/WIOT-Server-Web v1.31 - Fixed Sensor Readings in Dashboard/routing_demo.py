"""Routing tab demo: the real web server fed by a simulated routed LoRa network.

Starts server_web.py on temporary databases (no database or configuration file in
this folder is opened or changed) and pushes decoded gateway topology pages,
traffic batches, heartbeats and node STATUS reports through the same MQTT handler
a broker connection uses. No broker, no AES key, no hardware.

    set WIOT_ADMIN_PASSWORD=...      (also WIOT_SUPERVISOR_PASSWORD, WIOT_MONITOR_PASSWORD)
    python routing_demo.py [--port 8001] [--sensors 24] [--seed 7]

Open http://127.0.0.1:8001, sign in as admin (Company_1) and choose the Routing tab.

The simulated site: gateway 7, routers 101-103 under it, router 104 under 101 and
router 105 under 104 (three router hops), sensors 11 upwards spread over them. One sensor stops
reporting (silent), one reports no parent (orphaned), one reboots, one has a low
battery, and router links fail now and then. Reports come every minute so the tab
moves quickly; real nodes report every 10-15 minutes.
"""
import argparse
import os
import random
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
GATEWAY = 7
HOP_LIMIT = 6
COMPANY, REGION = 'Company_1', 'Region_1'
PREFIX = f'wiot/{COMPANY}/{REGION}'


class DemoSite:
    def __init__(self, sensors, rng, pb):
        self.rng, self.pb = rng, pb
        self.parent = {101: GATEWAY, 102: GATEWAY, 103: GATEWAY, 104: 101, 105: 104}
        homes = [101, 102, 103, 104, 105, GATEWAY]
        addresses = [11 + i for i in range(sensors)]   # sensor IDs never collide with the gateway or routers
        for i, address in enumerate(addresses):
            self.parent[address] = homes[i % len(homes)]
        self.routers = {101, 102, 103, 104, 105}
        self.silent = addresses[-1]      # stops after its first report
        self.orphan = addresses[-2]      # reports no parent
        self.low_battery = addresses[1]
        self.reboot = addresses[2]
        self.sequence = {a: self.rng.randrange(1, 400) for a in self.parent}
        self.frames = {a: self.rng.randrange(20, 60) for a in self.parent}
        self.next_report = {a: time.time() + self.rng.uniform(1, 25) for a in self.parent}
        self.reports = {a: 0 for a in self.parent}
        self.records = []
        self.command_sequence = 1

    def chain(self, address):
        path = [address]
        while path[-1] != GATEWAY and len(path) < 8:
            path.append(self.parent[path[-1]])
        return path

    def hops(self, address):
        return len(self.chain(address)) - 1

    def children(self, address):
        return [a for a, p in self.parent.items() if p == address]

    def record(self, kind, mtype, origin, sequence, peer, value=0, reason=0, target=0):
        self.records.append(dict(at=time.time(), kind=kind, type=mtype, origin=origin, sequence=sequence & 0xFFFF,
                                 peer=peer, value=value, reason=reason, target=target))

    def status(self, address, now):
        pb = self.pb
        self.reports[address] += 1
        if address == self.reboot and self.reports[address] == 3:
            self.frames[address] = 1       # counters restart: the server shows "rebooted"
            self.sequence[address] += 100  # the next counter reservation block
        self.frames[address] += self.rng.randrange(1, 4)
        self.sequence[address] += 1
        if self.rng.random() < 0.05:
            self.sequence[address] += 1    # one report lost on the way
        role = 2 if address in self.routers else 1
        parent = 0 if address == self.orphan else self.parent[address]
        msg = pb.Status_Message(node_id=address, sensor_id=1, timestamp=int(now),
                                battery_voltage=3.15 if address == self.low_battery else self.rng.uniform(3.6, 4.1),
                                flow_rate=self.rng.uniform(0, 12), active_sensor_count=1, sensor_mask=1)
        r = msg.routing
        r.role, r.parent, r.rank, r.gateway = role, parent, 255 if not parent else self.hops(address), GATEWAY
        r.neighbours = 2 + len(self.children(address))
        r.children = len(self.children(address)) if role == 2 else 0
        r.frames_sent = self.frames[address]
        r.retries = self.frames[address] // 9
        r.transaction_failures = self.frames[address] // 40
        r.forwarded = self.frames[address] * 3 if role == 2 else 0
        r.queue_peak = self.rng.randrange(1, 6) if role == 2 else 1
        r.parent_changes = 1
        if parent:
            first_hop = self.chain(address)[-2]
            self.record(7, 5, address, self.sequence[address], first_hop, value=HOP_LIMIT - self.hops(address) + 1)
        return msg

    def topology(self, sequence, uptime):
        pb = self.pb
        reachable = [a for a in self.parent if a not in (self.orphan,)]
        routes = [(a, self.chain(a)[-2]) for a in reachable]
        neighbours = self.children(GATEWAY)
        chunks = [routes[:8]] + [routes[i:i + 22] for i in range(8, len(routes), 22)]
        pages = []
        for index, chunk in enumerate(chunks):
            t = pb.Gateway_Topology(gateway_id=GATEWAY, network_id=0x47, uptime_seconds=int(uptime), sequence=sequence,
                                    page=index, pages=len(chunks), air_rate_bps=4800, hop_limit=HOP_LIMIT,
                                    beacon_interval_seconds=90, queue_depth=self.rng.randrange(0, 3),
                                    route_count=len(routes))
            if index == 0:
                h = t.health
                h.role, h.parent, h.rank, h.gateway = 3, 0, 0, GATEWAY
                h.neighbours, h.children = len(neighbours), len(neighbours)
                h.frames_sent, h.queue_peak = 400 + sequence * 7, 3
                for n in neighbours:
                    t.neighbours.add(address=n, rank=1, parent=GATEWAY, active=True,
                                     heard_age_seconds=self.rng.randrange(1, 80), accepting=True)
                t.neighbours.add(address=self.orphan, rank=255, parent=0, active=False, heard_age_seconds=300,
                                 failures=3, accepting=False)
            for origin, hop in chunk:
                t.routes.add(origin=origin, next_hop=hop, direct=origin == hop, expires_in_seconds=1700)
            pages.append(t)
        return pages

    def background_events(self):
        """Readings, commands, failures and duplicates between the STATUS reports."""
        rng = self.rng
        sensors = [a for a in self.parent if a not in self.routers and a not in (self.silent, self.orphan)]
        if rng.random() < 0.35:
            a = rng.choice(sensors)
            self.sequence[a] += 1
            self.record(7, 1, a, self.sequence[a], self.chain(a)[-2], value=HOP_LIMIT - self.hops(a) + 1)
        if rng.random() < 0.04:
            router = rng.choice(sorted(self.children(GATEWAY)))
            self.record(6, 2, GATEWAY, self.command_sequence, router, value=2)
        if rng.random() < 0.05:
            a = rng.choice(sensors)
            self.record(8, 1, a, self.sequence[a], self.chain(a)[-2])
        if rng.random() < 0.06:
            target = rng.choice(sensors)
            self.command_sequence += 1
            first = self.chain(target)[-2]
            self.record(0, 2, GATEWAY, self.command_sequence, first, value=1, target=target)
            if rng.random() < 0.2:
                self.record(16, 2, GATEWAY, self.command_sequence, 0x3FF, value=HOP_LIMIT, target=0x3FF)
        if rng.random() < 0.015:
            a = rng.choice(sensors)
            self.record(9, 1, a, self.sequence[a], self.chain(a)[-2], reason=1)

    def traffic(self, batch, uptime_ms):
        now = time.time()
        msg = self.pb.Gateway_Traffic(gateway_id=GATEWAY, uptime_ms=int(uptime_ms), batch_sequence=batch)
        for r in self.records[:24]:
            msg.records.add(age_ms=int((now - r['at']) * 1000), kind=r['kind'], type=r['type'], origin=r['origin'],
                            sequence=r['sequence'], peer=r['peer'], value=r['value'], reason=r['reason'],
                            target=r['target'])
        del self.records[:24]
        return msg


def run_site(server, site, stop):
    pb = server.messages_pb2
    started = time.time()
    batch = topology_seq = 0
    next_topology = next_heartbeat = next_traffic = started
    publish = lambda topic, message: server.on_mqtt_plaintext(topic, message.SerializeToString())
    while not stop.is_set():
        now = time.time()
        for address, due in list(site.next_report.items()):
            if now < due:
                continue
            if address == site.silent and site.reports[address] >= 1:
                site.next_report[address] = float('inf')
                continue
            publish(f'{PREFIX}/{address}/status', site.status(address, now))
            site.next_report[address] = now + 60 + site.rng.uniform(-6, 6)
        site.background_events()
        if now >= next_traffic and site.records:
            batch += 1
            publish(f'{PREFIX}/gateway/{GATEWAY}/traffic', site.traffic(batch, (now - started) * 1000))
            next_traffic = now + 2
        if now >= next_topology:
            topology_seq += 1
            for page in site.topology(topology_seq, now - started + 86400):
                publish(f'{PREFIX}/gateway/{GATEWAY}/topology', page)
            next_topology = now + 30
        if now >= next_heartbeat:
            publish(f'{PREFIX}/gateway/{GATEWAY}/status',
                    pb.Gateway_Status(gateway_id=GATEWAY, uptime_seconds=int(now - started + 86400),
                                      heartbeat_sequence=topology_seq, heartbeat_interval_seconds=30,
                                      uplink_transport=1, received_node_frames=batch * 3,
                                      forwarded_node_frames=batch * 3, has_node_uplink=True))
            next_heartbeat = now + 30
        stop.wait(0.5)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--port', type=int, default=8001)
    parser.add_argument('--sensors', type=int, default=24)
    parser.add_argument('--seed', type=int, default=7)
    args = parser.parse_args()
    if not 1 <= args.sensors <= 80:
        parser.error('--sensors must be 1..80 (sensor IDs 11..90 stay below the routers)')
    missing = [n for n in ('WIOT_ADMIN_PASSWORD', 'WIOT_SUPERVISOR_PASSWORD', 'WIOT_MONITOR_PASSWORD')
               if not os.environ.get(n)]
    if missing:
        sys.exit('Set ' + ', '.join(missing) + ' first: the demo creates its users in a temporary database.')
    data = tempfile.TemporaryDirectory(prefix='wiot-routing-demo-')
    os.chdir(data.name)                       # server_web keeps iot_data.db, logs and tenant DBs in the CWD
    sys.path.insert(0, str(HERE))
    import server_web as server
    from command_queue import CommandQueue
    from flash_archive import FlashArchive
    from routing_store import RoutingStore
    temp = Path(data.name)
    # Every store that otherwise sits next to the source files goes to the temporary folder.
    server._command_queue = CommandQueue(str(temp / 'command_lifecycle.db'), legacy_path=str(temp / 'none.db'))
    server._flash_archive = FlashArchive(temp / 'flash_archive.db')
    server._routing_store = RoutingStore(temp / 'routing.db')
    site = DemoSite(args.sensors, random.Random(args.seed), server.messages_pb2)
    stop = threading.Event()
    threading.Thread(target=run_site, args=(server, site, stop), daemon=True).start()
    print(f'Routing demo on http://127.0.0.1:{args.port} (temporary data in {data.name})')
    try:
        server.socketio.run(server.app, host='127.0.0.1', port=args.port, debug=False, allow_unsafe_werkzeug=True)
    finally:
        stop.set()


if __name__ == '__main__':
    main()
