"""Routed-LoRa network view for the Routing tab (WIOT_ROUTING_DESIGN.md, sections 8 and 10).

Inputs, all already decrypted and decoded by the MQTT path:
  * ``<prefix>/gateway/<gw>/topology``  Gateway_Topology pages (neighbours, reverse routes, health)
  * ``<prefix>/gateway/<gw>/traffic``   Gateway_Traffic batches (one record per radio event)
  * ``<prefix>/gateway/<gw>/status``    Gateway_Status heartbeat
  * ``<prefix>/<node>/status``          Status_Message.routing of every sensor node and router

One SQLite database, every row keyed by company and region (like flash_archive.db).
Validation fails closed: a message with an impossible value is rejected whole.
The class is thread-safe: the MQTT thread ingests while Flask threads read.
"""
import json
import sqlite3
import threading
import time
from contextlib import closing

from input_validation import company_id, integer
from region_topics import region_id

EVENT_KINDS = ('sent', 'received', 'ack_sent', 'ack_received', 'retry', 'alternate', 'hop_failed',
               'delivered', 'duplicate', 'dropped', 'parent_changed', 'parent_lost', 'neighbour_active',
               'neighbour_inactive', 'beacon_sent', 'beacon_discarded', 'flood_sent', 'mailbox_held',
               'mailbox_released', 'route_learned', 'expired')
MESSAGE_TYPES = {1: 'DATA', 2: 'CMD', 3: 'CMD_RESULT', 4: 'BEACON', 5: 'STATUS', 6: 'ACK',
                 7: 'JOIN_REQUEST', 8: 'JOIN_ACCEPT', 9: 'WAKE'}
DROP_REASONS = ('', 'queue full', 'hop limit', 'no route', 'expired', 'loop', 'reassembly',
                'gateway refused')
ROLES = {1: 'sensor', 2: 'router', 3: 'gateway'}

SINK = 0
BROADCAST = 0x3FF
MAX_ADDRESS = 1022
NO_RANK = 255
MAX_PAGES = 16
MAX_TRAFFIC_RECORDS = 64

DEFAULT_REPORT_S = 600          # assumed report period until two STATUS reports are seen
TOPOLOGY_STALE_S = 900          # gateway offline after three missed 5-minute snapshots
PAGE_ASSEMBLY_S = 120           # a snapshot whose pages do not all arrive is used as received
REBOOT_WINDOW_S = 3600          # "rebooted" state for an hour after a counter reset
TRAFFIC_RETENTION_S = 7 * 86400
LOW_BATTERY_V = 3.3             # only when the node reports a voltage (> 0)
ROUTER_CHILDREN_LIMIT = 20
QUEUE_PEAK_LIMIT = 18           # of the 20-entry relay queue
SEQUENCE_JUMP = 100             # larger gaps are reboot jumps (counter reservation block), not losses

COUNTER_FIELDS = ('neighbours', 'children', 'queue_peak', 'frames_sent', 'retries',
                  'transaction_failures', 'forwarded', 'dropped', 'parent_changes', 'duplicates')


def _address(value, label, allow_zero=False, allow_broadcast=False):
    value = int(value)
    if value == 0 and allow_zero:
        return 0
    if value == BROADCAST and allow_broadcast:
        return value
    if not 1 <= value <= MAX_ADDRESS:
        raise ValueError(f'{label} must be a routing address 1..{MAX_ADDRESS}')
    return value


def _rank(value):
    value = int(value)
    if value > NO_RANK:
        raise ValueError('Rank must be 0..255')
    return value


def _health(message):
    """Routing_Node -> dict, validated."""
    role = ROLES.get(int(message.role))
    if role is None:
        raise ValueError('Unknown routing role')
    data = {'role': role, 'parent': _address(message.parent, 'Parent', allow_zero=True),
            'rank': _rank(message.rank), 'gateway': _address(message.gateway, 'Gateway', allow_zero=True)}
    for name in COUNTER_FIELDS:
        data[name] = integer(int(getattr(message, name)), 0, 2**32 - 1, name)
    return data


class RoutingStore:
    """Network state per company and region; every query names both."""

    def __init__(self, path, clock=time.time):
        self.path = str(path)
        self.clock = clock
        self._lock = threading.RLock()
        self._pages = {}       # (company, region, gateway) -> pending snapshot
        self._inserts = 0
        with closing(self._db()) as db:
            db.executescript('''
                CREATE TABLE IF NOT EXISTS rt_gateway(
                    company TEXT, region TEXT, gateway INTEGER,
                    network INTEGER, air_rate INTEGER, hop_limit INTEGER, beacon_s INTEGER,
                    queue_depth INTEGER, route_count INTEGER, uptime_s INTEGER, topology_seq INTEGER,
                    last_topology INTEGER, last_traffic INTEGER, last_heartbeat INTEGER,
                    heartbeat TEXT, health TEXT, lost_records INTEGER DEFAULT 0,
                    PRIMARY KEY(company, region, gateway));
                CREATE TABLE IF NOT EXISTS rt_device(
                    company TEXT, region TEXT, address INTEGER,
                    role TEXT, parent INTEGER, rank INTEGER, gateway INTEGER,
                    first_seen INTEGER, last_seen INTEGER, last_status INTEGER,
                    report_s REAL, battery REAL, counters TEXT, rebooted_at INTEGER,
                    seq_last INTEGER, delivered INTEGER DEFAULT 0, missing INTEGER DEFAULT 0,
                    duplicates INTEGER DEFAULT 0, reboot_jumps INTEGER DEFAULT 0, last_hops INTEGER,
                    PRIMARY KEY(company, region, address));
                CREATE TABLE IF NOT EXISTS rt_neighbour(
                    company TEXT, region TEXT, gateway INTEGER, address INTEGER,
                    rank INTEGER, parent INTEGER, active INTEGER, heard_age_s INTEGER,
                    failures INTEGER, accepting INTEGER, updated INTEGER,
                    PRIMARY KEY(company, region, gateway, address));
                CREATE TABLE IF NOT EXISTS rt_route(
                    company TEXT, region TEXT, gateway INTEGER, origin INTEGER, next_hop INTEGER,
                    direct INTEGER, sleepy INTEGER, expires INTEGER, updated INTEGER,
                    PRIMARY KEY(company, region, gateway, origin));
                CREATE TABLE IF NOT EXISTS rt_parent_history(
                    id INTEGER PRIMARY KEY AUTOINCREMENT, company TEXT, region TEXT,
                    address INTEGER, parent INTEGER, rank INTEGER, at INTEGER);
                CREATE INDEX IF NOT EXISTS idx_rt_parent ON rt_parent_history(company, region, address, at);
                CREATE TABLE IF NOT EXISTS rt_traffic(
                    id INTEGER PRIMARY KEY AUTOINCREMENT, company TEXT, region TEXT, gateway INTEGER,
                    at_ms INTEGER, kind INTEGER, type INTEGER, origin INTEGER, sequence INTEGER,
                    peer INTEGER, value INTEGER, reason INTEGER, target INTEGER);
                CREATE INDEX IF NOT EXISTS idx_rt_traffic ON rt_traffic(company, region, at_ms);
                CREATE INDEX IF NOT EXISTS idx_rt_traffic_origin ON rt_traffic(company, region, origin, at_ms);
                CREATE TABLE IF NOT EXISTS rt_alarm(
                    id INTEGER PRIMARY KEY AUTOINCREMENT, company TEXT, region TEXT, address INTEGER,
                    kind TEXT, detail TEXT, raised INTEGER, cleared INTEGER);
                CREATE INDEX IF NOT EXISTS idx_rt_alarm ON rt_alarm(company, region, cleared);
            ''')
            # Additive migrations (server convention: ALTER TABLE in place).
            for column, kind in (('presence', 'TEXT'), ('presence_at', 'INTEGER')):
                try:
                    db.execute(f'ALTER TABLE rt_gateway ADD COLUMN {column} {kind}')
                except sqlite3.OperationalError:
                    pass
            db.commit()

    # ------------------------------------------------------------------ helpers
    def _db(self):
        db = sqlite3.connect(self.path, timeout=5)
        db.row_factory = sqlite3.Row
        return db

    @staticmethod
    def scope(company, region):
        return company_id(company), region_id(region)

    def _now(self, now):
        return int(self.clock() if now is None else now)

    @staticmethod
    def _touch_device(db, company, region, address, now, role=None, rank=None, seen=None):
        """Create the device if unknown; never downgrade a role learnt from its own STATUS."""
        row = db.execute('SELECT role, last_seen FROM rt_device WHERE company=? AND region=? AND address=?',
                         (company, region, address)).fetchone()
        if row is None:
            db.execute('INSERT INTO rt_device(company, region, address, role, parent, rank, gateway, first_seen, '
                       'last_seen) VALUES (?,?,?,?,0,?,0,?,?)',
                       (company, region, address, role or 'unknown', NO_RANK if rank is None else rank, now, seen))
            return
        updates, values = [], []
        if role and (row['role'] in ('unknown', None) or role == 'gateway'):
            updates.append('role=?'); values.append(role)
        if seen is not None and (row['last_seen'] is None or seen > row['last_seen']):
            updates.append('last_seen=?'); values.append(seen)
        if updates:
            db.execute(f'UPDATE rt_device SET {", ".join(updates)} WHERE company=? AND region=? AND address=?',
                       (*values, company, region, address))

    # ------------------------------------------------------------------ ingest
    def ingest_topology(self, company, region, gateway, message, now=None):
        """One Gateway_Topology page. Returns True when a complete snapshot was applied."""
        company, region = self.scope(company, region)
        gateway = _address(gateway, 'Gateway')
        now = self._now(now)
        if message.gateway_id != gateway:
            raise ValueError(f'Gateway ID mismatch - topic={gateway}, payload={message.gateway_id}')
        pages, page = int(message.pages), int(message.page)
        if not 1 <= pages <= MAX_PAGES or page >= pages:
            raise ValueError('Invalid topology page numbering')
        if len(message.neighbours) > 16 or len(message.routes) > 64:
            raise ValueError('Topology page too large')
        neighbours = [{'address': _address(n.address, 'Neighbour'), 'rank': _rank(n.rank),
                       'parent': _address(n.parent, 'Neighbour parent', allow_zero=True),
                       'active': bool(n.active), 'heard_age_s': integer(n.heard_age_seconds, 0, 2**32 - 1, 'Age'),
                       'failures': integer(n.failures, 0, 255, 'Failures'), 'accepting': bool(n.accepting)}
                      for n in message.neighbours]
        routes = [{'origin': _address(r.origin, 'Route origin'), 'next_hop': _address(r.next_hop, 'Next hop'),
                   'direct': bool(r.direct), 'sleepy': bool(r.sleepy),
                   'expires_in_s': integer(r.expires_in_seconds, 0, 86400, 'Route expiry')} for r in message.routes]
        health = _health(message.health) if message.HasField('health') else None
        header = {'network': integer(message.network_id, 1, 254, 'Network ID'),
                  'air_rate': integer(message.air_rate_bps, 0, 1000000, 'Air rate'),
                  'hop_limit': integer(message.hop_limit, 0, 7, 'Hop limit'),
                  'beacon_s': integer(message.beacon_interval_seconds, 0, 86400, 'Beacon interval'),
                  'queue_depth': integer(message.queue_depth, 0, 1000, 'Queue depth'),
                  'route_count': integer(message.route_count, 0, 4096, 'Route count'),
                  'uptime_s': integer(message.uptime_seconds, 0, 2**63 - 1, 'Uptime'),
                  'sequence': integer(message.sequence, 0, 2**32 - 1, 'Snapshot sequence')}
        with self._lock:
            key = (company, region, gateway)
            pending = self._pages.get(key)
            if pending is None or pending['sequence'] != header['sequence'] or now - pending['started'] > PAGE_ASSEMBLY_S:
                if pending is not None and pending['sequence'] != header['sequence']:
                    self._apply_snapshot(pending, partial=True)   # an older snapshot that never completed
                pending = {'key': key, 'sequence': header['sequence'], 'pages': pages, 'seen': set(),
                           'started': now, 'header': header, 'health': None, 'neighbours': None, 'routes': []}
                self._pages[key] = pending
            pending['seen'].add(page)
            pending['header'] = header
            pending['now'] = now
            if page == 0:
                pending['health'] = health
                pending['neighbours'] = neighbours
            pending['routes'].extend(routes)
            if len(pending['seen']) < pages:
                return False
            del self._pages[key]
            self._apply_snapshot(pending, partial=False)
            return True

    def _apply_snapshot(self, snapshot, partial):
        company, region, gateway = snapshot['key']
        now = snapshot.get('now', snapshot['started'])
        h = snapshot['header']
        with closing(self._db()) as db:
            db.execute('''INSERT INTO rt_gateway(company, region, gateway, network, air_rate, hop_limit, beacon_s,
                              queue_depth, route_count, uptime_s, topology_seq, last_topology, health)
                          VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)
                          ON CONFLICT(company, region, gateway) DO UPDATE SET network=excluded.network,
                              air_rate=excluded.air_rate, hop_limit=excluded.hop_limit, beacon_s=excluded.beacon_s,
                              queue_depth=excluded.queue_depth, route_count=excluded.route_count,
                              uptime_s=excluded.uptime_s, topology_seq=excluded.topology_seq,
                              last_topology=excluded.last_topology,
                              health=COALESCE(excluded.health, rt_gateway.health)''',
                       (company, region, gateway, h['network'], h['air_rate'], h['hop_limit'], h['beacon_s'],
                        h['queue_depth'], h['route_count'], h['uptime_s'], h['sequence'], now,
                        json.dumps(snapshot['health']) if snapshot['health'] else None))
            self._touch_device(db, company, region, gateway, now, role='gateway', rank=0, seen=now)
            db.execute('UPDATE rt_device SET rank=0, parent=0, gateway=? WHERE company=? AND region=? AND address=?',
                       (gateway, company, region, gateway))
            if snapshot['neighbours'] is not None:
                db.execute('DELETE FROM rt_neighbour WHERE company=? AND region=? AND gateway=?',
                           (company, region, gateway))
                for n in snapshot['neighbours']:
                    db.execute('INSERT INTO rt_neighbour VALUES (?,?,?,?,?,?,?,?,?,?,?)',
                               (company, region, gateway, n['address'], n['rank'], n['parent'], int(n['active']),
                                n['heard_age_s'], n['failures'], int(n['accepting']), now))
                    self._touch_device(db, company, region, n['address'], now, rank=n['rank'],
                                       seen=now - n['heard_age_s'])
            if not partial or snapshot['routes']:
                if not partial:
                    db.execute('DELETE FROM rt_route WHERE company=? AND region=? AND gateway=?',
                               (company, region, gateway))
                for r in snapshot['routes']:
                    db.execute('INSERT OR REPLACE INTO rt_route VALUES (?,?,?,?,?,?,?,?,?)',
                               (company, region, gateway, r['origin'], r['next_hop'], int(r['direct']),
                                int(r['sleepy']), now + r['expires_in_s'], now))
                    self._touch_device(db, company, region, r['origin'], now)
            db.commit()

    def ingest_traffic(self, company, region, gateway, message, now_ms=None):
        """One Gateway_Traffic batch. Returns the normalized records (for the live view)."""
        company, region = self.scope(company, region)
        gateway = _address(gateway, 'Gateway')
        now_ms = int(self.clock() * 1000) if now_ms is None else int(now_ms)
        if message.gateway_id != gateway:
            raise ValueError(f'Gateway ID mismatch - topic={gateway}, payload={message.gateway_id}')
        if len(message.records) > MAX_TRAFFIC_RECORDS:
            raise ValueError('Traffic batch too large')
        records = []
        for r in message.records:
            if r.kind >= len(EVENT_KINDS) or r.type > 15 or r.reason >= len(DROP_REASONS):
                raise ValueError('Unknown traffic record code')
            if r.age_ms > 86400 * 1000 or r.sequence > 0xFFFF or r.value > 255:
                raise ValueError('Traffic record out of range')
            records.append({
                'at_ms': now_ms - int(r.age_ms), 'gateway': gateway, 'kind': int(r.kind),
                'kind_name': EVENT_KINDS[r.kind], 'type': int(r.type),
                'type_name': MESSAGE_TYPES.get(int(r.type), str(r.type)),
                'origin': _address(r.origin, 'Origin'), 'sequence': int(r.sequence),
                'peer': _address(r.peer, 'Peer', allow_zero=True, allow_broadcast=True),
                'value': int(r.value), 'reason': int(r.reason), 'reason_name': DROP_REASONS[r.reason],
                'target': _address(r.target, 'Target', allow_zero=True, allow_broadcast=True)})
        now = now_ms // 1000
        with self._lock, closing(self._db()) as db:
            row = db.execute('SELECT hop_limit FROM rt_gateway WHERE company=? AND region=? AND gateway=?',
                             (company, region, gateway)).fetchone()
            hop_limit = row['hop_limit'] if row and row['hop_limit'] else 6
            db.execute('''INSERT INTO rt_gateway(company, region, gateway, last_traffic, lost_records)
                          VALUES (?,?,?,?,?) ON CONFLICT(company, region, gateway) DO UPDATE SET
                          last_traffic=excluded.last_traffic, lost_records=excluded.lost_records''',
                       (company, region, gateway, now, int(message.lost_records)))
            self._touch_device(db, company, region, gateway, now, role='gateway', rank=0, seen=now)
            for rec in records:
                db.execute('INSERT INTO rt_traffic(company, region, gateway, at_ms, kind, type, origin, sequence, '
                           'peer, value, reason, target) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)',
                           (company, region, gateway, rec['at_ms'], rec['kind'], rec['type'], rec['origin'],
                            rec['sequence'], rec['peer'], rec['value'], rec['reason'], rec['target']))
                if rec['kind_name'] == 'delivered':
                    rec['hops'] = max(1, hop_limit - rec['value'] + 1)
                    self._account_delivery(db, company, region, rec, rec['at_ms'] // 1000)
                elif rec['kind_name'] == 'duplicate':
                    db.execute('UPDATE rt_device SET duplicates=duplicates+1 WHERE company=? AND region=? '
                               'AND address=?', (company, region, rec['origin']))
            self._inserts += len(records)
            if self._inserts >= 5000:
                self._inserts = 0
                db.execute('DELETE FROM rt_traffic WHERE at_ms < ?', ((now - TRAFFIC_RETENTION_S) * 1000,))
            db.commit()
        return records

    def _account_delivery(self, db, company, region, rec, seen):
        """Sequence-gap accounting per origin (design 5.8): lost, late, reboot jump, duplicate."""
        origin = rec['origin']
        if rec['type_name'] not in ('DATA', 'STATUS', 'CMD_RESULT'):
            return
        self._touch_device(db, company, region, origin, seen, seen=seen)
        row = db.execute('SELECT seq_last FROM rt_device WHERE company=? AND region=? AND address=?',
                         (company, region, origin)).fetchone()
        last = row['seq_last']
        sequence = rec['sequence']
        sets = ['delivered=delivered+1', 'last_hops=?']
        values = [rec['hops']]
        if last is not None:
            delta = (sequence - last) & 0xFFFF
            if delta == 0:
                sets = ['duplicates=duplicates+1']
                values = []
            elif delta < 0x8000:
                if delta <= SEQUENCE_JUMP:
                    sets.append('missing=missing+?'); values.append(delta - 1)
                else:
                    sets.append('reboot_jumps=reboot_jumps+1')
                sets.append('seq_last=?'); values.append(sequence)
            else:
                # A late copy that fills an earlier gap.
                sets.append('missing=MAX(0, missing-1)')
        else:
            sets.append('seq_last=?'); values.append(sequence)
        db.execute(f'UPDATE rt_device SET {", ".join(sets)} WHERE company=? AND region=? AND address=?',
                   (*values, company, region, origin))

    def ingest_status(self, company, region, node, routing, battery=0.0, now=None):
        """Status_Message.routing of one node. Returns True if the node changed parent or rebooted."""
        company, region = self.scope(company, region)
        node = _address(node, 'Node')
        now = self._now(now)
        data = _health(routing)
        if data['role'] == 'gateway':
            raise ValueError('A sensor STATUS cannot report the gateway role')
        changed = False
        with self._lock, closing(self._db()) as db:
            self._touch_device(db, company, region, node, now, seen=now)
            row = db.execute('SELECT * FROM rt_device WHERE company=? AND region=? AND address=?',
                             (company, region, node)).fetchone()
            previous = json.loads(row['counters']) if row['counters'] else None
            rebooted_at = row['rebooted_at']
            if previous and (data['frames_sent'] < previous.get('frames_sent', 0) or
                             data['parent_changes'] < previous.get('parent_changes', 0)):
                rebooted_at = now
                changed = True
            report_s = row['report_s']
            if row['last_status']:
                interval = now - row['last_status']
                if 5 <= interval <= 86400:
                    report_s = interval if report_s is None else 0.7 * report_s + 0.3 * interval
            if row['parent'] != data['parent'] or row['role'] != data['role']:
                db.execute('INSERT INTO rt_parent_history(company, region, address, parent, rank, at) '
                           'VALUES (?,?,?,?,?,?)', (company, region, node, data['parent'], data['rank'], now))
                changed = changed or row['parent'] != data['parent']
            counters = {k: data[k] for k in COUNTER_FIELDS}
            db.execute('UPDATE rt_device SET role=?, parent=?, rank=?, gateway=?, last_seen=?, last_status=?, '
                       'report_s=?, battery=?, counters=?, rebooted_at=? WHERE company=? AND region=? AND address=?',
                       (data['role'], data['parent'], data['rank'], data['gateway'], now, now, report_s,
                        float(battery or 0.0), json.dumps(counters), rebooted_at, company, region, node))
            if data['parent']:
                self._touch_device(db, company, region, data['parent'], now)
            db.commit()
        return changed

    def ingest_gateway_status(self, company, region, gateway, message, now=None):
        """Gateway_Status heartbeat on <prefix>/gateway/<gw>/status."""
        company, region = self.scope(company, region)
        gateway = _address(gateway, 'Gateway')
        now = self._now(now)
        if message.gateway_id != gateway:
            raise ValueError(f'Gateway ID mismatch - topic={gateway}, payload={message.gateway_id}')
        health = _health(message.routing) if message.HasField('routing') else None
        heartbeat = {'uptime_s': int(message.uptime_seconds), 'sequence': int(message.heartbeat_sequence),
                     'interval_s': int(message.heartbeat_interval_seconds),
                     'transport': {1: 'Wi-Fi', 2: 'SIM800'}.get(int(message.uplink_transport), 'unknown'),
                     'received': int(message.received_node_frames), 'forwarded': int(message.forwarded_node_frames),
                     'failures': int(message.forward_failures), 'wdt_resets': int(message.wdt_reset_count),
                     'power_resets': int(message.power_reset_count),
                     'outbox_pending': int(message.outbox_pending), 'outbox_dropped': int(message.outbox_dropped)}
        with self._lock, closing(self._db()) as db:
            db.execute('''INSERT INTO rt_gateway(company, region, gateway, last_heartbeat, heartbeat, health)
                          VALUES (?,?,?,?,?,?) ON CONFLICT(company, region, gateway) DO UPDATE SET
                          last_heartbeat=excluded.last_heartbeat, heartbeat=excluded.heartbeat,
                          health=COALESCE(excluded.health, rt_gateway.health)''',
                       (company, region, gateway, now, json.dumps(heartbeat),
                        json.dumps(health) if health else None))
            self._touch_device(db, company, region, gateway, now, role='gateway', rank=0, seen=now)
            db.commit()

    def ingest_presence(self, company, region, gateway, payload, now=None):
        """<prefix>/gateway/<gw>/presence: b'online' (retained) or the Last Will b'offline'."""
        company, region = self.scope(company, region)
        gateway = _address(gateway, 'Gateway')
        now = self._now(now)
        state = {b'online': 'online', b'offline': 'offline'}.get(bytes(payload))
        if state is None:
            raise ValueError('Presence must be online or offline')
        with self._lock, closing(self._db()) as db:
            db.execute('''INSERT INTO rt_gateway(company, region, gateway, presence, presence_at) VALUES (?,?,?,?,?)
                          ON CONFLICT(company, region, gateway) DO UPDATE SET presence=excluded.presence,
                          presence_at=excluded.presence_at''', (company, region, gateway, state, now))
            self._touch_device(db, company, region, gateway, now, role='gateway', rank=0,
                               seen=now if state == 'online' else None)
            db.commit()
        return state

    # ------------------------------------------------------------------ views
    @staticmethod
    def device_state(device, now):
        """ok | late | silent | orphaned | rebooted | unknown (design 10.2 node colours)."""
        if device['role'] == 'gateway':
            return 'ok' if device['last_seen'] and now - device['last_seen'] <= TOPOLOGY_STALE_S else 'silent'
        if not device['last_seen']:
            return 'unknown'
        interval = device['report_s'] or DEFAULT_REPORT_S
        age = now - device['last_seen']
        if age > max(3 * interval, 1800):
            return 'silent'
        if device['last_status'] and (device['parent'] == 0 or device['rank'] == NO_RANK):
            return 'orphaned'
        if age > 1.5 * interval + 60:
            return 'late'
        if device['rebooted_at'] and now - device['rebooted_at'] < REBOOT_WINDOW_S:
            return 'rebooted'
        return 'ok'

    def _devices(self, db, company, region, now):
        devices = []
        for row in db.execute('SELECT * FROM rt_device WHERE company=? AND region=? ORDER BY address',
                              (company, region)):
            d = dict(row)
            d['counters'] = json.loads(d['counters']) if d['counters'] else {}
            d['state'] = self.device_state(d, now)
            d['age_s'] = now - d['last_seen'] if d['last_seen'] else None
            total = d['delivered'] + d['missing']
            d['delivery_ratio'] = round(d['delivered'] / total, 4) if total else None
            devices.append(d)
        return devices

    def _alarm_conditions(self, devices, gateways, now):
        active = {}
        for d in devices:
            a = d['address']
            if d['role'] == 'gateway':
                continue
            if d['state'] == 'silent':
                active[(a, 'silent')] = f'No frame for {d["age_s"] // 60} min'
            elif d['state'] == 'orphaned':
                active[(a, 'orphaned')] = 'Node reports no parent'
            if 0 < (d['battery'] or 0) < LOW_BATTERY_V:
                active[(a, 'low_battery')] = f'Battery {d["battery"]:.2f} V'
            c = d['counters']
            if d['role'] == 'router' and (c.get('children', 0) > ROUTER_CHILDREN_LIMIT or
                                          c.get('queue_peak', 0) >= QUEUE_PEAK_LIMIT):
                active[(a, 'router_overloaded')] = (f'{c.get("children", 0)} children, '
                                                    f'queue peak {c.get("queue_peak", 0)}')
        for g in gateways:
            if not g['online']:
                active[(g['gateway'], 'gateway_offline')] = (
                    'MQTT connection lost (Last Will)' if g.get('presence') == 'offline'
                    else 'No topology, traffic or heartbeat for 15 min')
        return active

    def _evaluate_alarms(self, db, company, region, devices, gateways, now):
        """Persist raise/clear transitions; returns (raised, cleared) lists."""
        active = self._alarm_conditions(devices, gateways, now)
        open_rows = {(r['address'], r['kind']): r for r in db.execute(
            'SELECT * FROM rt_alarm WHERE company=? AND region=? AND cleared IS NULL', (company, region))}
        raised, cleared = [], []
        for key, detail in active.items():
            if key not in open_rows:
                db.execute('INSERT INTO rt_alarm(company, region, address, kind, detail, raised) VALUES (?,?,?,?,?,?)',
                           (company, region, key[0], key[1], detail, now))
                raised.append({'address': key[0], 'kind': key[1], 'detail': detail})
            elif open_rows[key]['detail'] != detail:
                db.execute('UPDATE rt_alarm SET detail=? WHERE id=?', (detail, open_rows[key]['id']))
        for key, row in open_rows.items():
            if key not in active:
                db.execute('UPDATE rt_alarm SET cleared=? WHERE id=?', (now, row['id']))
                cleared.append({'address': key[0], 'kind': key[1]})
        return raised, cleared

    def _gateways(self, db, company, region, now):
        gateways = []
        for row in db.execute('SELECT * FROM rt_gateway WHERE company=? AND region=? ORDER BY gateway',
                              (company, region)):
            g = dict(row)
            g['health'] = json.loads(g['health']) if g['health'] else None
            g['heartbeat'] = json.loads(g['heartbeat']) if g['heartbeat'] else None
            presence_at = g.get('presence_at') or 0
            alive = [g['last_topology'] or 0, g['last_traffic'] or 0, g['last_heartbeat'] or 0]
            if g.get('presence') == 'online':
                alive.append(presence_at)
            last = max(alive)
            g['last_seen'] = last or None
            # The broker's Last Will is authoritative until the gateway is heard again.
            left = g.get('presence') == 'offline' and presence_at >= last
            g['online'] = bool(last) and now - last <= TOPOLOGY_STALE_S and not left
            gateways.append(g)
        return gateways

    def evaluate(self, company, region, now=None):
        """Alarm transitions only (called after each ingest)."""
        company, region = self.scope(company, region)
        now = self._now(now)
        with self._lock, closing(self._db()) as db:
            devices = self._devices(db, company, region, now)
            gateways = self._gateways(db, company, region, now)
            result = self._evaluate_alarms(db, company, region, devices, gateways, now)
            db.commit()
        return result

    def snapshot(self, company, region, now=None):
        """Everything the Routing tab draws: devices, links, gateways, KPIs, alarms."""
        company, region = self.scope(company, region)
        now = self._now(now)
        with self._lock, closing(self._db()) as db:
            devices = self._devices(db, company, region, now)
            gateways = self._gateways(db, company, region, now)
            self._evaluate_alarms(db, company, region, devices, gateways, now)
            db.commit()
            known = {d['address'] for d in devices}
            links = []
            parents = {}
            for d in devices:
                if d['role'] != 'gateway' and d['parent'] and d['parent'] in known:
                    parents[d['address']] = d['parent']
            neighbours = [dict(r) for r in db.execute(
                'SELECT * FROM rt_neighbour WHERE company=? AND region=?', (company, region))]
            for n in neighbours:
                # A gateway neighbour whose own beacon names the gateway as parent.
                if n['address'] not in parents and n['parent'] == n['gateway']:
                    parents[n['address']] = n['gateway']
            routes = [dict(r) for r in db.execute(
                'SELECT * FROM rt_route WHERE company=? AND region=? AND expires>?', (company, region, now))]
            for r in routes:
                # A direct child without its own STATUS yet: the reverse route proves the link.
                if r['direct'] and r['origin'] not in parents:
                    parents[r['origin']] = r['gateway']
            for child, parent in sorted(parents.items()):
                links.append({'from': child, 'to': parent, 'kind': 'parent'})
            for n in neighbours:
                if parents.get(n['address']) != n['gateway']:
                    links.append({'from': n['address'], 'to': n['gateway'], 'kind': 'neighbour',
                                  'active': bool(n['active'])})
            for d in devices:
                d['parent_effective'] = parents.get(d['address'], 0)
            alarms = [dict(r) for r in db.execute(
                'SELECT address, kind, detail, raised FROM rt_alarm WHERE company=? AND region=? '
                'AND cleared IS NULL ORDER BY raised DESC', (company, region))]
            hour = db.execute('SELECT COUNT(*) AS n, SUM(kind=6) AS failed, SUM(kind=9) AS dropped '
                              'FROM rt_traffic WHERE company=? AND region=? AND at_ms>=? AND kind IN (6,7,9)',
                              (company, region, (now - 3600) * 1000)).fetchone()
            delivered_hour = db.execute('SELECT COUNT(*) FROM rt_traffic WHERE company=? AND region=? AND at_ms>=? '
                                        'AND kind=7', (company, region, (now - 3600) * 1000)).fetchone()[0]
        nodes = [d for d in devices if d['role'] != 'gateway']
        hops = [d['last_hops'] for d in nodes if d['last_hops']]
        delivered = sum(d['delivered'] for d in nodes)
        missing = sum(d['missing'] for d in nodes)
        routers = [d for d in nodes if d['role'] == 'router']
        kpis = {
            'nodes_total': len(nodes),
            'nodes_online': sum(d['state'] in ('ok', 'late', 'rebooted') for d in nodes),
            'routers': len(routers),
            'gateways_online': sum(g['online'] for g in gateways),
            'gateways_total': len(gateways),
            'average_hops': round(sum(hops) / len(hops), 2) if hops else None,
            'delivery_ratio': round(delivered / (delivered + missing), 4) if delivered + missing else None,
            'delivered_last_hour': delivered_hour,
            'hop_failures_last_hour': int(hour['failed'] or 0),
            'drops_last_hour': int(hour['dropped'] or 0),
            'retries_reported': sum(d['counters'].get('retries', 0) for d in nodes),
            'router_queue_peak': max([d['counters'].get('queue_peak', 0) for d in routers] or [0]),
        }
        return {'company': company, 'region': region, 'generated_at': now, 'devices': devices,
                'links': links, 'gateways': gateways, 'routes': routes, 'kpis': kpis, 'alarms': alarms}

    def command_gateway(self, company, region, node, now=None):
        """Gateway that should carry a command to a routed node (design 10.1).

        Returns (gateway, reason), or (None, reason) for a node this store does not
        know as a routed device (a direct-MQTT node keeps its legacy topic). Order:
        the gateway that last delivered a frame from the node within three report
        periods, a gateway with a live reverse route, the gateway in the node's
        STATUS, any online gateway (it floods a bounded copy), then the last known one.
        """
        company, region = self.scope(company, region)
        node = _address(node, 'Node')
        now = self._now(now)
        with self._lock, closing(self._db()) as db:
            device = db.execute('SELECT * FROM rt_device WHERE company=? AND region=? AND address=?',
                                (company, region, node)).fetchone()
            if device is None or device['role'] == 'gateway':
                return None, 'not a routed device'
            gateways = {g['gateway']: g for g in self._gateways(db, company, region, now)}
            online = {g for g, row in gateways.items() if row['online']}
            fresh_ms = int(3 * (device['report_s'] or DEFAULT_REPORT_S) * 1000)
            heard = db.execute('SELECT gateway, MAX(at_ms) AS at FROM rt_traffic WHERE company=? AND region=? '
                               'AND origin=? AND kind=7 GROUP BY gateway ORDER BY at DESC',
                               (company, region, node)).fetchall()
            for row in heard:
                if row['gateway'] in online and now * 1000 - row['at'] <= fresh_ms:
                    return row['gateway'], 'last heard'
            routes = db.execute('SELECT gateway FROM rt_route WHERE company=? AND region=? AND origin=? '
                                'AND expires>? ORDER BY updated DESC', (company, region, node, now)).fetchall()
            for row in routes:
                if row['gateway'] in online:
                    return row['gateway'], 'reverse route'
            if device['gateway'] in online:
                return device['gateway'], 'node status'
            if online:
                best = max(online, key=lambda g: (gateways[g]['route_count'] or 0, -g))
                return best, 'fallback flood'
            last = heard[0]['gateway'] if heard else (device['gateway'] or None)
            return (last, 'offline gateway') if last else (None, 'no gateway known')

    def broadcast_gateways(self, company, region, now=None):
        """Every gateway of the region (online first): each floods its own tree."""
        company, region = self.scope(company, region)
        now = self._now(now)
        with self._lock, closing(self._db()) as db:
            gateways = self._gateways(db, company, region, now)
        return [g['gateway'] for g in sorted(gateways, key=lambda g: (not g['online'], g['gateway']))]

    def traffic(self, company, region, since_ms=None, limit=300, address=None):
        company, region = self.scope(company, region)
        limit = integer(limit, 1, 5000, 'Limit')
        query = 'SELECT * FROM rt_traffic WHERE company=? AND region=?'
        args = [company, region]
        if since_ms is not None:
            query += ' AND at_ms>=?'; args.append(int(since_ms))
        if address is not None:
            query += ' AND (origin=? OR peer=? OR target=?)'; args += [address] * 3
        query += ' ORDER BY at_ms DESC, id DESC LIMIT ?'
        args.append(limit)
        with closing(self._db()) as db:
            rows = [dict(r) for r in db.execute(query, args)]
        for r in rows:
            r['kind_name'] = EVENT_KINDS[r['kind']] if r['kind'] < len(EVENT_KINDS) else str(r['kind'])
            r['type_name'] = MESSAGE_TYPES.get(r['type'], str(r['type']))
            r['reason_name'] = DROP_REASONS[r['reason']] if r['reason'] < len(DROP_REASONS) else ''
            r.pop('company', None); r.pop('region', None)
        return list(reversed(rows))

    def node(self, company, region, address, now=None):
        """Inspector: one device, its parent history, routes through it and recent traffic."""
        company, region = self.scope(company, region)
        address = _address(address, 'Node')
        now = self._now(now)
        with self._lock, closing(self._db()) as db:
            devices = {d['address']: d for d in self._devices(db, company, region, now)}
            if address not in devices:
                return None
            history = [dict(r) for r in db.execute(
                'SELECT parent, rank, at FROM rt_parent_history WHERE company=? AND region=? AND address=? '
                'ORDER BY at DESC, id DESC LIMIT 20', (company, region, address))]
            via = [dict(r) for r in db.execute(
                'SELECT gateway, origin, next_hop, direct, sleepy, expires FROM rt_route WHERE company=? '
                'AND region=? AND (origin=? OR next_hop=?) AND expires>?', (company, region, address, address, now))]
            alarms = [dict(r) for r in db.execute(
                'SELECT kind, detail, raised, cleared FROM rt_alarm WHERE company=? AND region=? AND address=? '
                'ORDER BY raised DESC LIMIT 20', (company, region, address))]
        device = devices[address]
        children = sorted(a for a, d in devices.items() if d['parent'] == address and a != address)
        return {'device': device, 'parent_history': history, 'routes': via, 'children': children,
                'alarms': alarms, 'traffic': self.traffic(company, region, limit=50, address=address)}
