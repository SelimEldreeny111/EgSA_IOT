#!/usr/bin/env python3
"""WIOT routing bench logger (bench test plan, section 2.1).

capture  Read the debug console of every board at once and stamp each line with
         one PC clock, so latencies between boards can be measured. Lines typed
         here are sent to the boards:
             S1 ignore 1        send "ignore 1" to the board labelled S1
             all ignore none    send a line to every board
             mark R1 off        write a note into the log ("power off R1 now")
             quit               stop (Ctrl+C works too)

    python bench_log.py capture --port G1=COM7 --port R1=COM5 --port S1=COM6
    python bench_log.py capture --port G1=COM7 --port S1=COM6 --duration 86400 --quiet

         Output: <out>/combined.log (all boards, in time order) and <out>/<label>.log.
         Default <out>: bench_logs/<date>_<time> under the current folder.

analyze  Read a capture and report what the bench plan asks for: uplink delivery
         and latency by hop count, command round trips, sleeping-node wakes,
         parent changes, drops, resets, outbox use and the last counters.

    python bench_log.py analyze bench_logs/20261202_101500 [--json report.json]

Needs pyserial for capture only (pip install pyserial). Reading the boards never
changes them; only lines you type are sent.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
import threading
import time
from collections import defaultdict
from datetime import datetime
from pathlib import Path

STAMP = '%Y-%m-%d %H:%M:%S'
LINE_RE = re.compile(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) (\S+) ([|>]) ?(.*)$')
PREFIX_RE = re.compile(r'^\[tick_ms=(\d+)\]\[(\w+)\]\[(\w+)\]\s?(.*)$')
EVENT_RE = re.compile(r'^([a-z][a-z0-9_]*)\b(.*)$')
FIELD_RE = re.compile(r'(\w+)=(\S+)')
NOTE_LABEL = '--'
SINK, BROADCAST = 0, 1023
TYPE_STATUS = 5
DROP_REASONS = {0: 'none', 1: 'queue full', 2: 'hop limit', 3: 'no route', 4: 'expired', 5: 'loop',
                6: 'reassembly', 7: 'refused'}
TYPE_NAMES = {1: 'DATA', 2: 'CMD', 3: 'CMD_RESULT', 4: 'BEACON', 5: 'STATUS', 6: 'ACK'}


def stamp(ts: float) -> str:
    return datetime.fromtimestamp(ts).strftime(STAMP) + f'.{int(ts * 1000) % 1000:03d}'


def parse_stamp(text: str) -> float:
    return datetime.strptime(text[:19], STAMP).timestamp() + int(text[20:23]) / 1000.0


# --------------------------------------------------------------------------- capture
class Recorder:
    """Writes combined.log and one file per board; thread safe."""

    def __init__(self, out: Path, labels, echo=True, show=None, clock=time.time):
        out.mkdir(parents=True, exist_ok=True)
        self.out = out
        self.clock = clock
        self.echo = echo
        self.show = re.compile(show) if show else None
        self.lock = threading.Lock()
        self.combined = open(out / 'combined.log', 'a', encoding='utf-8', newline='\n')
        self.files = {label: open(out / f'{label}.log', 'a', encoding='utf-8', newline='\n') for label in labels}
        self.lines = 0

    def _write(self, label: str, marker: str, text: str, ts=None):
        line = f'{stamp(self.clock() if ts is None else ts)} {label} {marker} {text}'
        with self.lock:
            self.combined.write(line + '\n')
            self.combined.flush()
            if label in self.files and marker == '|':
                self.files[label].write(line + '\n')
                self.files[label].flush()
            self.lines += 1
            if self.echo and (self.show is None or marker != '|' or self.show.search(text)):
                print(line, flush=True)

    def received(self, label, text, ts=None):
        self._write(label, '|', text, ts)

    def sent(self, label, text):
        self._write(label, '>', text)

    def note(self, text):
        self._write(NOTE_LABEL, '|', text)

    def close(self):
        with self.lock:
            self.combined.close()
            for f in self.files.values():
                f.close()


def open_serial(device: str, baud: int):
    import serial  # pyserial, imported only for capture
    return serial.Serial(device, baud, timeout=0.2, write_timeout=1.0)


class PortReader(threading.Thread):
    """One board: read bytes, stamp each completed line, reopen the port after an error."""

    def __init__(self, label, device, baud, recorder, stop, opener=open_serial, retry_s=2.0):
        super().__init__(daemon=True, name=f'reader-{label}')
        self.label, self.device, self.baud = label, device, baud
        self.recorder, self.stop, self.opener, self.retry_s = recorder, stop, opener, retry_s
        self.port = None
        self.write_lock = threading.Lock()
        self.buffer = bytearray()
        self.last_error = None

    def run(self):
        while not self.stop.is_set():
            try:
                if self.port is None:
                    self.port = self.opener(self.device, self.baud)
                    self.recorder.note(f'{self.label} opened {self.device} at {self.baud}')
                    self.last_error = None
                waiting = getattr(self.port, 'in_waiting', 0) or 1
                data = self.port.read(waiting)
                if data:
                    self._feed(data)
            except Exception as exc:  # serial.SerialException, OSError: adapter unplugged
                if str(exc) != self.last_error:  # once per distinct error, not every retry of a long soak
                    self.recorder.note(f'{self.label} port error on {self.device}: {exc}; retrying every '
                                       f'{self.retry_s:g} s')
                    self.last_error = str(exc)
                self._close()
                self.stop.wait(self.retry_s)
        self._close()

    def _feed(self, data: bytes):
        self.buffer.extend(data)
        while True:
            end = self.buffer.find(b'\n')
            if end < 0:
                break
            raw = bytes(self.buffer[:end]).rstrip(b'\r')
            del self.buffer[:end + 1]
            if raw:
                self.recorder.received(self.label, raw.decode('utf-8', errors='replace'))
        if len(self.buffer) > 4096:  # a board printing without newlines: keep the log moving
            self.recorder.received(self.label, bytes(self.buffer).decode('utf-8', errors='replace'))
            self.buffer.clear()

    def send(self, text: str) -> bool:
        with self.write_lock:
            port = self.port
            if port is None:
                return False
            try:
                port.write(text.encode('utf-8') + b'\r\n')
                return True
            except Exception as exc:
                self.recorder.note(f'{self.label} write failed: {exc}')
                return False

    def _close(self):
        port, self.port = self.port, None
        if port is not None:
            try:
                port.close()
            except Exception:
                pass


def handle_input(line: str, readers: dict, recorder: Recorder) -> bool:
    """One typed line. Returns False on quit."""
    text = line.strip()
    if not text:
        return True
    if text.lower() in ('quit', 'exit'):
        return False
    head, _, rest = text.partition(' ')
    if head.lower() == 'mark':
        recorder.note(f'MARK {rest}'.rstrip())
        return True
    targets = list(readers) if head.lower() == 'all' else [label for label in readers if label.lower() == head.lower()]
    if not targets or not rest:
        print(f'Type "<label> <text>" with a label of {", ".join(readers)}, "all <text>", "mark <note>" or "quit".',
              flush=True)
        return True
    for label in targets:
        if readers[label].send(rest):
            recorder.sent(label, rest)
        else:
            recorder.note(f'{label} not connected: "{rest}" not sent')
    return True


def parse_ports(specs):
    ports = {}
    for spec in specs:
        label, sep, device = spec.partition('=')
        if not sep or not label or not device or not re.fullmatch(r'[A-Za-z0-9_]+', label):
            raise ValueError(f'--port must be LABEL=DEVICE (e.g. S1=COM6), got "{spec}"')
        if label in ports or label.lower() in ('all', 'mark', 'quit', 'exit') or label == NOTE_LABEL:
            raise ValueError(f'label "{label}" is used twice or reserved')
        ports[label] = device
    if not ports:
        raise ValueError('give at least one --port LABEL=DEVICE')
    return ports


def capture(args, opener=open_serial, stdin=None, retry_s=2.0) -> Path:
    ports = parse_ports(args.port)
    out = Path(args.out) if args.out else Path('bench_logs') / datetime.now().strftime('%Y%m%d_%H%M%S')
    recorder = Recorder(out, ports, echo=not args.quiet, show=args.show)
    stop = threading.Event()
    readers = {label: PortReader(label, device, args.baud, recorder, stop, opener, retry_s)
               for label, device in ports.items()}
    recorder.note('capture started: ' + ' '.join(f'{label}={device}' for label, device in ports.items()))
    for reader in readers.values():
        reader.start()

    def typed():
        # Only "quit" stops: closed input (an unattended run) keeps capturing until --duration or Ctrl+C.
        source = stdin if stdin is not None else sys.stdin
        for line in source:
            if not handle_input(line, readers, recorder):
                stop.set()
                return

    threading.Thread(target=typed, daemon=True, name='stdin').start()
    print(f'Capturing to {out}. Type "<label> <text>", "mark <note>" or "quit".', flush=True)
    deadline = time.monotonic() + args.duration if args.duration else None
    try:
        while not stop.is_set():
            if deadline is not None and time.monotonic() >= deadline:
                break
            stop.wait(0.2)
    except KeyboardInterrupt:
        pass
    stop.set()
    for reader in readers.values():
        reader.join(timeout=2.0)
    recorder.note(f'capture stopped after {recorder.lines} lines')
    recorder.close()
    print(f'Saved {out}. Next: python {Path(__file__).name} analyze "{out}"', flush=True)
    return out


# --------------------------------------------------------------------------- analysis
def parse_device_text(text: str):
    """(event, fields, tick_ms, level) for one board line; event is None for free text."""
    tick = level = None
    m = PREFIX_RE.match(text)
    if m:
        tick, level, _module, text = int(m.group(1)), m.group(2), m.group(3), m.group(4)
    m = EVENT_RE.match(text.strip())
    if not m:
        return None, {}, tick, level
    event, rest = m.group(1), m.group(2)
    fields = dict(FIELD_RE.findall(rest))
    if not fields and event not in ('heartbeat',):
        return None, {}, tick, level  # ordinary prose ("Gateway alive; ...")
    return event, fields, tick, level


def num(fields, key, default=None):
    value = fields.get(key)
    if value is None:
        return default
    m = re.match(r'-?\d+', value)
    return int(m.group(0)) if m else default


def percentile(values, p):
    """Nearest-rank percentile."""
    if not values:
        return None
    ordered = sorted(values)
    rank = max(1, -(-len(ordered) * p // 100))
    return ordered[int(rank) - 1]


def summary(values):
    return {'count': len(values), 'p50_s': percentile(values, 50), 'p95_s': percentile(values, 95),
            'max_s': max(values) if values else None}


def read_capture(path: Path):
    path = Path(path)
    if path.is_dir():
        path = path / 'combined.log'
    records = []
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = LINE_RE.match(line.rstrip('\n'))
            if not m:
                continue
            records.append((parse_stamp(m.group(1)), m.group(2), m.group(3), m.group(4)))
    records.sort(key=lambda r: r[0])  # stable: same-millisecond lines keep file order
    return path, records


def analyze(path, settle_s=60.0, max_latency_s=600.0):
    path, records = read_capture(path)
    devices = {}                      # label -> info
    boots = defaultdict(int)
    tick_resets = defaultdict(int)
    last_tick = {}
    status_tx = defaultdict(list)      # origin -> [[ts, paired]]
    rx_seen = {}                       # (origin, seq) -> first ts
    duplicates = defaultdict(int)
    latencies = defaultdict(list)      # hops -> [s]
    per_origin_latency = defaultdict(list)
    commands = {}                      # request -> {ts, target, label}
    command_rtt = []
    replies_by_request = defaultdict(set)
    parent_changes, parent_lost, neighbour_events = [], [], []
    drops = defaultdict(int)
    drop_lines = []
    expired = defaultdict(int)
    failures = []
    outbox = defaultdict(lambda: {'stored': 0, 'published': 0, 'store_failed': 0, 'last_pending': None})
    last_stats, bench_filter = {}, {}
    wakes = defaultdict(lambda: {'warm': 0, 'cold': 0, 'report_after_wake_s': []})
    pending_wake = {}                   # origin -> wake ts (sleepy nodes)
    marks, sent = [], []
    first = records[0][0] if records else None
    last = records[-1][0] if records else None

    def address_of(label):
        return devices.get(label, {}).get('address')

    for ts, label, marker, text in records:
        if label == NOTE_LABEL:
            if text.startswith('MARK'):
                marks.append({'time': stamp(ts), 'note': text[4:].strip()})
            continue
        if marker == '>':
            sent.append({'time': stamp(ts), 'board': label, 'text': text})
            continue
        event, f, tick, _level = parse_device_text(text)
        if tick is not None:
            if label in last_tick and tick + 1000 < last_tick[label]:
                tick_resets[label] += 1
            last_tick[label] = tick
        if event is None:
            continue
        if event == 'route_start':
            boots[label] += 1
            info = devices.setdefault(label, {})
            info.update(role=f.get('role'), address=num(f, 'address'), hop_limit=num(f, 'hop_limit', 6),
                        sleepy=num(f, 'sleepy', 0), network=num(f, 'network'))
            if info['sleepy']:
                kind = 'warm' if num(f, 'warm', 0) else 'cold'
                wakes[label][kind] += 1
                pending_wake[info['address']] = (ts, label)
        elif event == 'status_tx':
            origin = num(f, 'node', address_of(label))
            if origin is not None:
                status_tx[origin].append([ts, False])
        elif event == 'route_rx' and devices.get(label, {}).get('role') == 'gateway':
            origin, seq, mtype = num(f, 'origin'), num(f, 'seq'), num(f, 'type')
            if origin is None or seq is None:
                continue
            key = (origin, seq, mtype)
            if key in rx_seen:
                duplicates[origin] += 1
                continue
            rx_seen[key] = ts
            if mtype != TYPE_STATUS:
                continue
            hops = devices[label].get('hop_limit', 6) - num(f, 'hops_left', 0) + 1
            # Pair with the latest unpaired status_tx of this origin before the reception:
            # a lost report then stays unpaired instead of shifting every later pair.
            candidates = [t for t in status_tx.get(origin, []) if not t[1] and t[0] <= ts and ts - t[0] <= max_latency_s]
            if candidates:
                tx = max(candidates, key=lambda t: t[0])
                tx[1] = True
                latency = ts - tx[0]
                latencies[hops].append(latency)
                per_origin_latency[origin].append(latency)
            if origin in pending_wake:
                wake_ts, wake_label = pending_wake.pop(origin)
                wakes[wake_label]['report_after_wake_s'].append(ts - wake_ts)
        elif event == 'route_cmd_queued':
            request = f.get('request')
            if request is not None:
                commands[request] = {'ts': ts, 'target': num(f, 'target'), 'gateway': label}
        elif event == 'reply_rx':
            request, source = f.get('request'), num(f, 'source')
            if request in commands and (request, source) not in replies_by_request:
                replies_by_request[request].add(source)
                command_rtt.append({'request': request, 'command': f.get('command'), 'source': source,
                                    'target': commands[request]['target'], 'rtt_s': ts - commands[request]['ts']})
        elif event == 'route_parent':
            parent_changes.append({'time': stamp(ts), 'board': label, 'parent': num(f, 'parent'),
                                   'rank': num(f, 'rank')})
        elif event == 'route_parent_lost':
            parent_lost.append({'time': stamp(ts), 'board': label, 'parent': num(f, 'parent')})
        elif event in ('route_neighbour_inactive', 'route_neighbour_active'):
            neighbour_events.append({'time': stamp(ts), 'board': label, 'event': event[16:],
                                     'neighbour': num(f, 'neighbour')})
        elif event == 'route_drop':
            reason = DROP_REASONS.get(num(f, 'reason'), f.get('reason'))
            drops[(label, reason)] += 1
            drop_lines.append({'time': stamp(ts), 'board': label, 'reason': reason, 'origin': num(f, 'origin'),
                               'type': TYPE_NAMES.get(num(f, 'type'), f.get('type'))})
        elif event == 'route_expired':
            expired[(label, TYPE_NAMES.get(num(f, 'type'), f.get('type')))] += 1
        elif event in ('route_delivery_dropped', 'route_counter_save_failed', 'outbox_store_failed',
                       'gateway_event_queue_full', 'command_queue_full', 'status_tx_failed'):
            failures.append({'time': stamp(ts), 'board': label, 'event': event, 'detail': text.strip()})
            if event == 'outbox_store_failed':
                outbox[label]['store_failed'] += 1
        elif event == 'outbox_stored':
            outbox[label]['stored'] += 1
            outbox[label]['last_pending'] = num(f, 'pending')
        elif event == 'outbox_published':
            outbox[label]['published'] += 1
            outbox[label]['last_pending'] = num(f, 'left')
        elif event == 'route_stats':
            last_stats[label] = dict(f)
        elif event == 'route_bench_filter':
            bench_filter[label] = f.get('ignore')

    delivery = {}
    for origin, sends in sorted(status_tx.items()):
        counted = [t for t in sends if last is None or t[0] <= last - settle_s]
        delivered = sum(1 for t in counted if t[1])
        delivery[origin] = {'sent': len(counted), 'delivered': delivered, 'lost': len(counted) - delivered,
                            'in_flight_excluded': len(sends) - len(counted), 'duplicates': duplicates.get(origin, 0),
                            'ratio': round(delivered / len(counted), 4) if counted else None,
                            'latency': summary(per_origin_latency.get(origin, []))}
    unanswered = [{'request': r, 'target': c['target'], 'gateway': c['gateway'], 'queued': stamp(c['ts'])}
                  for r, c in commands.items()
                  if not replies_by_request.get(r) and (last is None or c['ts'] <= last - settle_s)]
    all_latency = [v for values in latencies.values() for v in values]
    return {
        'capture': str(path),
        'start': stamp(first) if first else None,
        'end': stamp(last) if last else None,
        'minutes': round((last - first) / 60.0, 1) if records else 0.0,
        # A sleeping node resets on every wake: only its extra cold starts are faults.
        'devices': {label: dict(info, boots=boots[label],
                                resets=(max(0, wakes[label]['cold'] - 1) if info.get('sleepy') and label in wakes
                                        else max(boots[label] - 1, tick_resets[label])),
                                filter=bench_filter.get(label))
                    for label, info in sorted(devices.items())},
        'delivery': delivery,
        'latency_by_hops': {str(h): summary(v) for h, v in sorted(latencies.items())},
        'latency_all': summary(all_latency),
        'commands': {'sent': len(commands), 'replies': len(command_rtt),
                     'round_trip': summary([c['rtt_s'] for c in command_rtt]), 'unanswered': unanswered,
                     'details': command_rtt},
        'sleeping_nodes': {label: dict(w, report_after_wake=summary(w['report_after_wake_s']))
                           for label, w in wakes.items()},
        'parent_changes': parent_changes,
        'parent_lost': parent_lost,
        'neighbour_events': neighbour_events,
        'drops': [{'board': b, 'reason': r, 'count': n} for (b, r), n in sorted(drops.items())],
        'drop_lines': drop_lines,
        'expired': [{'board': b, 'type': t, 'count': n} for (b, t), n in sorted(expired.items())],
        'failures': failures,
        'outbox': dict(outbox),
        'last_route_stats': last_stats,
        'marks': marks,
        'sent': sent,
    }


def fmt(value, digits=2):
    if value is None:
        return '-'
    return f'{value:.{digits}f}' if isinstance(value, float) else str(value)


def table(headers, rows):
    rows = [[fmt(c) for c in r] for r in rows]
    widths = [max(len(str(h)), *(len(r[i]) for r in rows)) if rows else len(str(h)) for i, h in enumerate(headers)]
    lines = ['  '.join(str(h).ljust(w) for h, w in zip(headers, widths))]
    lines += ['  '.join(c.ljust(w) for c, w in zip(r, widths)) for r in rows]
    return '\n'.join('  ' + line for line in lines)


def render(report) -> str:
    out = [f"WIOT routing bench report: {report['capture']}",
           f"{report['start']} -> {report['end']} ({report['minutes']} min), {len(report['devices'])} devices", '']
    out.append('Devices')
    out.append(table(['board', 'role', 'address', 'sleepy', 'boots', 'resets', 'filter'],
                     [[b, d.get('role'), d.get('address'), d.get('sleepy'), d['boots'], d['resets'], d.get('filter')]
                      for b, d in report['devices'].items()]))
    out += ['', 'Uplink STATUS delivery (status_tx on the node -> route_rx at a gateway; the last minute is in flight)']
    out.append(table(['origin', 'sent', 'delivered', 'lost', 'ratio', 'dup', 'p50 s', 'p95 s', 'max s'],
                     [[o, d['sent'], d['delivered'], d['lost'], d['ratio'], d['duplicates'], d['latency']['p50_s'],
                       d['latency']['p95_s'], d['latency']['max_s']] for o, d in report['delivery'].items()]))
    out += ['', 'Uplink latency by hop count']
    rows = [[h, s['count'], s['p50_s'], s['p95_s'], s['max_s']] for h, s in report['latency_by_hops'].items()]
    a = report['latency_all']
    rows.append(['all', a['count'], a['p50_s'], a['p95_s'], a['max_s']])
    out.append(table(['hops', 'count', 'p50 s', 'p95 s', 'max s'], rows))
    c = report['commands']
    rt = c['round_trip']
    out += ['', f"Commands: {c['sent']} queued at gateways, {c['replies']} replies; gateway round trip "
                f"p50 {fmt(rt['p50_s'])} s, p95 {fmt(rt['p95_s'])} s, max {fmt(rt['max_s'])} s"]
    for u in c['unanswered']:
        out.append(f"  no reply: request {u['request']} to {u['target']} via {u['gateway']} at {u['queued']}")
    if report['sleeping_nodes']:
        out += ['', 'Sleeping nodes (report = first delivered STATUS after the wake)']
        out.append(table(['board', 'warm wakes', 'cold starts', 'reports', 'p50 s', 'p95 s', 'max s'],
                         [[b, w['warm'], w['cold'], w['report_after_wake']['count'], w['report_after_wake']['p50_s'],
                           w['report_after_wake']['p95_s'], w['report_after_wake']['max_s']]
                          for b, w in report['sleeping_nodes'].items()]))
    out += ['', f"Parent changes ({len(report['parent_changes'])}), parents lost ({len(report['parent_lost'])})"]
    for p in report['parent_changes']:
        out.append(f"  {p['time']}  {p['board']}: parent {p['parent']}, rank {p['rank']}")
    for p in report['parent_lost']:
        out.append(f"  {p['time']}  {p['board']}: lost parent {p['parent']}")
    out += ['', 'Drops and expiries' if report['drops'] or report['expired'] else 'Drops and expiries: none']
    for d in report['drops']:
        out.append(f"  {d['board']}: {d['count']} x route_drop ({d['reason']})")
    for e in report['expired']:
        out.append(f"  {e['board']}: {e['count']} x route_expired ({e['type']})")
    out += ['', f"Failures: {len(report['failures']) or 'none'}"]
    for f in report['failures']:
        out.append(f"  {f['time']}  {f['board']}: {f['detail']}")
    if report['outbox']:
        out += ['', 'Gateway flash outbox']
        out.append(table(['board', 'stored', 'published', 'store failed', 'pending at end'],
                         [[b, o['stored'], o['published'], o['store_failed'], o['last_pending']]
                          for b, o in report['outbox'].items()]))
    if report['last_route_stats']:
        out += ['', 'Last route_stats']
        keys = ['parent', 'rank', 'neighbours', 'queue', 'sent', 'retries', 'forwarded', 'delivered', 'drops',
                'parent_changes']
        out.append(table(['board'] + keys, [[b] + [s.get(k) for k in keys]
                                            for b, s in sorted(report['last_route_stats'].items())]))
    if report['marks']:
        out += ['', 'Marks'] + [f"  {m['time']}  {m['note']}" for m in report['marks']]
    return '\n'.join(out) + '\n'


# --------------------------------------------------------------------------- main
def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command', required=True)
    cap = sub.add_parser('capture', help='log every board on one clock and send typed commands')
    cap.add_argument('--port', action='append', default=[], metavar='LABEL=DEVICE', help='e.g. S1=COM6; repeat')
    cap.add_argument('--baud', type=int, default=115200)
    cap.add_argument('--out', help='output folder (default bench_logs/<date>_<time>)')
    cap.add_argument('--duration', type=float, help='stop after this many seconds (unattended soak)')
    cap.add_argument('--quiet', action='store_true', help='do not echo board lines here')
    cap.add_argument('--show', help='echo only board lines matching this regular expression (e.g. "route_|status_tx")')
    ana = sub.add_parser('analyze', help='report delivery, latency, commands and routing events of a capture')
    ana.add_argument('capture', help='capture folder or its combined.log')
    ana.add_argument('--json', help='also write the full report as JSON')
    ana.add_argument('--settle', type=float, default=60.0, help='reports this close to the end count as in flight')
    args = parser.parse_args(argv)
    if args.command == 'capture':
        try:
            capture(args)
        except ValueError as exc:
            parser.error(str(exc))
        return 0
    report = analyze(Path(args.capture), settle_s=args.settle)
    print(render(report), end='')
    if args.json:
        Path(args.json).write_text(json.dumps(report, indent=2), encoding='utf-8')
    return 0


if __name__ == '__main__':
    sys.exit(main())
