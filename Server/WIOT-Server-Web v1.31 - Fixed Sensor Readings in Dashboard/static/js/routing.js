/* Routing tab: live map of the routed LoRa network (WIOT_ROUTING_DESIGN.md section 10).
 *
 * Data: /api/routing/network (devices, parent and neighbour links, gateways, KPIs, alarms),
 * /api/routing/traffic (radio events recorded at the gateways) and /api/routing/node/<id>.
 * Live: Socket.IO 'routing_traffic' (animated), 'routing_update' and 'routing_alarm'.
 * Every network string reaches the page through textContent or safeHtml, never raw HTML.
 * The pure functions at the top are exported for tests/test_routing_view.js.
 */
'use strict';

const RT_MESSAGE_TYPES = {1: 'DATA', 2: 'CMD', 3: 'CMD_RESULT', 4: 'BEACON', 5: 'STATUS', 6: 'ACK', 9: 'WAKE'};
const RT_TYPE_CLASS = {DATA: 'data', STATUS: 'data', CMD: 'cmd', CMD_RESULT: 'cmd', WAKE: 'cmd',
                       ACK: 'ack', BEACON: 'beacon', MQTT: 'mqtt'};
const RT_STATE_LABELS = {ok: 'OK', late: 'Late', silent: 'Silent', orphaned: 'No parent',
                         rebooted: 'Rebooted', unknown: 'Not reported'};
const RT_EVENT_LABELS = {
    sent: 'Sent', delivered: 'Delivered', duplicate: 'Duplicate discarded', dropped: 'Dropped',
    hop_failed: 'Hop failed', flood_sent: 'Flood sent', expired: 'Expired', retry: 'Retry',
};
const RT_ALARM_LABELS = {silent: 'Silent node', orphaned: 'Orphaned node', low_battery: 'Low battery',
                         router_overloaded: 'Router overloaded', gateway_offline: 'Gateway offline'};
const RT_SINK = 0, RT_BROADCAST = 0x3FF, RT_MAX_ANIMATIONS = 16;

/** Role-prefixed short label: GW 7, R 101, N 12. */
function rtNodeLabel(device) {
    const prefix = {gateway: 'GW', router: 'R', sensor: 'N'}[device.role] || '?';
    return `${prefix} ${device.address}`;
}

function rtAddressLabel(address) {
    if (address === RT_SINK) return '0x000 · server';
    if (address === RT_BROADCAST) return '0x3FF · every node';
    return `${address} · 0x${Number(address).toString(16).toUpperCase().padStart(3, '0')}`;
}

function rtFormatAge(seconds) {
    if (seconds === null || seconds === undefined) return '—';
    if (seconds < 60) return `${Math.max(0, Math.round(seconds))} s ago`;
    if (seconds < 3600) return `${Math.round(seconds / 60)} min ago`;
    if (seconds < 172800) return `${(seconds / 3600).toFixed(1)} h ago`;
    return `${Math.round(seconds / 86400)} d ago`;
}

/** address -> parent used for drawing (STATUS parent, else the gateway's view). */
function rtParentMap(devices) {
    const known = new Set(devices.map(d => d.address));
    const parents = new Map();
    for (const d of devices) {
        const parent = d.parent_effective || 0;
        if (d.role !== 'gateway' && parent && parent !== d.address && known.has(parent)) parents.set(d.address, parent);
    }
    return parents;
}

/** [origin, ..., gateway] through the parent chain, or null when the chain breaks or loops. */
function rtPathUp(parents, origin, isGateway, limit = 8) {
    const path = [origin];
    let node = origin;
    while (!isGateway(node)) {
        const next = parents.get(node);
        if (next === undefined || path.includes(next) || path.length > limit) return null;
        path.push(next);
        node = next;
    }
    return path;
}

/** Hops a frame takes from its origin to the gateway that recorded it. */
function rtUplinkPath(parents, origin, gateway, isGateway) {
    const path = rtPathUp(parents, origin, isGateway);
    if (path && path[path.length - 1] === gateway) return path;
    return origin === gateway ? [gateway] : [origin, gateway]; // tree unknown or changed: draw it direct
}

/** Hops of a command from the gateway down to its target. */
function rtDownlinkPath(parents, gateway, target, isGateway) {
    return rtUplinkPath(parents, target, gateway, isGateway).slice().reverse();
}

const RT_SIZES = {gateway: [96, 42], router: [82, 38], sensor: [68, 36], unknown: [68, 36]};
const RT_COMPACT_SIZES = {gateway: [86, 38], router: [66, 32], sensor: [22, 22], unknown: [22, 22]};

/**
 * Layered tree layout: gateways on top, each device one row below its parent,
 * children centred under their parent. Four or more leaves under one parent are
 * stacked in two or three sub-rows so a 100-sensor site stays readable; devices
 * with no path to a gateway go to a separate bottom row.
 */
function rtLayout(devices) {
    const byAddress = new Map(devices.map(d => [d.address, d]));
    const parents = rtParentMap(devices);
    const children = new Map();
    for (const [child, parent] of parents) {
        if (!children.has(parent)) children.set(parent, []);
        children.get(parent).push(child);
    }
    for (const list of children.values()) list.sort((a, b) => a - b);
    const gateways = devices.filter(d => d.role === 'gateway').map(d => d.address).sort((a, b) => a - b);
    const total = devices.length;
    const compact = total > 40;
    const sizes = compact ? RT_COMPACT_SIZES : RT_SIZES;
    const spacing = compact ? 44 : 92;
    const placed = new Map();      // address -> {slot, depth, sub}
    const visited = new Set();
    const subRows = new Map();     // depth -> max sub-rows
    let slot = 0;

    function place(address, depth) {
        visited.add(address);
        const kids = (children.get(address) || []).filter(k => !visited.has(k));
        kids.forEach(k => visited.add(k));
        const branches = kids.filter(k => (children.get(k) || []).length);
        const leaves = kids.filter(k => !(children.get(k) || []).length);
        const xs = [];
        for (const k of branches) { visited.delete(k); xs.push(place(k, depth + 1)); }
        const stackRows = leaves.length >= 9 ? 3 : (leaves.length >= 4 ? 2 : 1);
        const columns = Math.ceil(leaves.length / stackRows);
        for (let i = 0; i < leaves.length; i++) {
            const column = Math.floor(i / stackRows), sub = i % stackRows;
            placed.set(leaves[i], {slot: slot + column, depth: depth + 1, sub});
            subRows.set(depth + 1, Math.max(subRows.get(depth + 1) || 1, sub + 1));
            if (sub === 0) xs.push(slot + column);
        }
        slot += columns;
        let x;
        if (xs.length) {
            x = (Math.min(...xs) + Math.max(...xs)) / 2;
        } else {
            x = slot++;
        }
        placed.set(address, {slot: x, depth, sub: 0});
        return x;
    }

    for (const gateway of gateways) {
        place(gateway, 0);
        slot += 0.5; // gap between gateway trees
    }
    const unattached = devices.filter(d => !visited.has(d.address)).map(d => d.address).sort((a, b) => a - b);
    let maxDepth = 0;
    for (const p of placed.values()) maxDepth = Math.max(maxDepth, p.depth);
    const rowGap = compact ? 86 : 104, subGap = compact ? 30 : 46;
    const rowY = [];
    let y = 128;
    for (let d = 0; d <= maxDepth; d++) {
        rowY[d] = y;
        y += rowGap + ((subRows.get(d) || 1) - 1) * subGap;
    }
    const noRouteY = unattached.length ? y + 10 : null;
    const margin = 64;
    const slots = Math.max(slot, unattached.length, 1);
    const width = Math.max(760, Math.ceil(margin * 2 + (slots - 1) * spacing + 100));
    const height = (noRouteY ?? y - rowGap) + 80;
    const positions = new Map();
    for (const [address, p] of placed) {
        const device = byAddress.get(address);
        const [w, h] = sizes[device.role] || sizes.unknown;
        positions.set(address, {x: margin + 50 + p.slot * spacing, y: rowY[p.depth] + p.sub * subGap, w, h,
                                depth: p.depth, device});
    }
    unattached.forEach((address, i) => {
        const device = byAddress.get(address);
        const [w, h] = sizes[device.role] || sizes.unknown;
        positions.set(address, {x: margin + 50 + i * spacing, y: noRouteY + 34, w, h, depth: null, device});
    });
    const serverX = gateways.length
        ? gateways.reduce((sum, g) => sum + positions.get(g).x, 0) / gateways.length : width / 2;
    return {width, height, compact, positions, parents, gateways, unattached, noRouteY,
            server: {x: serverX, y: 44, w: 230, h: 44}};
}

/** Field-by-field view of one recorded radio event (like the flow page's "Frame on air"). */
function rtFrameFields(record, gateway) {
    const type = record.type_name || RT_MESSAGE_TYPES[record.type] || String(record.type);
    const atGateway = record.kind_name === 'delivered' || record.kind_name === 'duplicate' || record.kind_name === 'dropped';
    const source = atGateway ? record.peer : record.gateway;
    const destination = atGateway ? record.gateway : record.peer;
    const hopCount = record.kind_name === 'delivered' ? `${record.value} left on arrival` : '—';
    return {
        type,
        header: [
            ['Type', `${type} (version 5)`, '1 B', ''],
            ['Network ID', gateway && gateway.network ? `0x${gateway.network.toString(16).toUpperCase().padStart(2, '0')}` : '—', '1 B', ''],
            ['Source', rtAddressLabel(source), '2 B', 'per hop'],
            ['Destination', rtAddressLabel(destination), '2 B', 'per hop'],
            ['Origin', rtAddressLabel(record.origin), '2 B', 'end to end'],
            ['Final destination', rtAddressLabel(record.target ?? RT_SINK), '2 B', 'end to end'],
            ['Sequence number', String(record.sequence), '2 B', 'end to end'],
            ['Hop count', hopCount, '3 bits', 'per hop'],
            ['Length', '—', '1 B', ''],
        ],
        security: [['Version', '1 · AES-128-CBC envelope', '1 B'], ['Flags', 'Encrypted', '1 B']],
        summary: `Recorded by gateway ${record.gateway}: ${RT_EVENT_LABELS[record.kind_name] || record.kind_name}` +
            (record.hops ? `, ${record.hops} radio hop${record.hops === 1 ? '' : 's'}` : '') +
            (record.reason_name ? ` (${record.reason_name})` : '') + '.',
    };
}

/** One traffic-table line: [event label, css class, detail]. */
function rtDescribe(record) {
    const label = RT_EVENT_LABELS[record.kind_name] || record.kind_name;
    let cls = 'ok', detail = '';
    if (record.kind_name === 'delivered') detail = record.hops ? `${record.hops} hop${record.hops === 1 ? '' : 's'}` : '';
    if (record.kind_name === 'sent') detail = record.value > 1 ? `attempt ${record.value}` : '';
    if (record.kind_name === 'hop_failed') { cls = 'bad'; detail = `${record.value} attempts`; }
    if (record.kind_name === 'dropped' || record.kind_name === 'expired') { cls = 'bad'; detail = record.reason_name || ''; }
    if (record.kind_name === 'duplicate') cls = 'muted';
    if (record.target === RT_BROADCAST) detail = (detail ? detail + ', ' : '') + 'all nodes';
    else if (record.type_name === 'CMD' && record.target) detail = (detail ? detail + ', ' : '') + `to ${record.target}`;
    return [label, cls, detail];
}

if (typeof module !== 'undefined') {
    module.exports = {rtNodeLabel, rtAddressLabel, rtFormatAge, rtParentMap, rtPathUp, rtUplinkPath,
                      rtDownlinkPath, rtLayout, rtFrameFields, rtDescribe, RT_STATE_LABELS};
}

/* ======================================================================= browser */
if (typeof document !== 'undefined') (function () {
    const NS = 'http://www.w3.org/2000/svg';
    const reduceMotion = window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    const RT = {
        network: null, layout: null, selected: null, paused: false, replay: null, traffic: [],
        frame: null, framePinned: false, frameFor: null, active: 0, skipped: 0, visible: false, pending: null,
        poll: null, loading: false, centred: false,
    };
    const $ = id => document.getElementById(id);
    /** Concatenate fragments built above with safeHtml/fragment (already escaped). */
    const joinFragments = items => fragment([items.map(item => (item && item.value) || '').join('')]);
    const scopeMatches = data => data && data.company === getSelectedCompany() && data.region === getSelectedRegion();

    function svg(tag, attrs, parent, text) {
        const el = document.createElementNS(NS, tag);
        for (const [k, v] of Object.entries(attrs || {})) el.setAttribute(k, v);
        if (text !== undefined) el.textContent = text;
        if (parent) parent.appendChild(el);
        return el;
    }

    // ------------------------------------------------------------------ data
    async function loadNetwork() {
        if (RT.loading) return;
        RT.loading = true;
        const company = getSelectedCompany(), region = getSelectedRegion();
        try {
            const response = await fetch('/api/routing/network?' + new URLSearchParams({company, region}));
            if (!response.ok) throw new Error(`HTTP ${response.status}`);
            const network = await response.json();
            if (company !== getSelectedCompany() || region !== getSelectedRegion()) return;
            RT.network = network;
            render();
        } catch (error) {
            setLive(false, 'Offline');
            console.warn('Routing network unavailable', error);
        } finally {
            RT.loading = false;
        }
    }

    async function loadTraffic() {
        const company = getSelectedCompany(), region = getSelectedRegion();
        try {
            const response = await fetch('/api/routing/traffic?' + new URLSearchParams({company, region, limit: '200'}));
            if (!response.ok) return;
            const body = await response.json();
            if (company !== getSelectedCompany() || region !== getSelectedRegion()) return;
            RT.traffic = body.records || [];
            renderTraffic();
        } catch (error) { console.warn('Routing traffic unavailable', error); }
    }

    function scheduleReload() {
        clearTimeout(RT.pending);
        RT.pending = setTimeout(loadNetwork, 1200);
    }

    // ------------------------------------------------------------------ rendering
    function render() {
        const net = RT.network;
        if (!net) return;
        $('rt-scope').textContent = `${net.company} / ${net.region}`;
        renderKpis(net.kpis);
        renderMap(net);
        renderAlarms(net.alarms || []);
        if (RT.selected !== null) loadInspector(RT.selected); else renderInspectorEmpty();
        setLive(!RT.paused && !RT.replay, RT.replay ? 'Replay' : (RT.paused ? 'Paused' : 'Live'));
    }

    function renderKpis(k) {
        const pct = v => v === null || v === undefined ? '—' : `${(v * 100).toFixed(1)} %`;
        const set = (id, value, sub) => { $(id).textContent = value; if (sub !== undefined) $(id + '-sub').textContent = sub; };
        set('rt-k-nodes', `${k.nodes_online} / ${k.nodes_total}`, 'online');
        set('rt-k-gateways', `${k.gateways_online} / ${k.gateways_total}`, `${k.routers} router${k.routers === 1 ? '' : 's'}`);
        set('rt-k-hops', k.average_hops ?? '—', 'last report per node');
        set('rt-k-delivery', pct(k.delivery_ratio), 'sequence gaps');
        set('rt-k-delivered', k.delivered_last_hour, `${k.hop_failures_last_hour} hop failures · ${k.drops_last_hour} drops`);
        set('rt-k-queue', `${k.router_queue_peak} / 20`, 'router queue peak');
    }

    function renderMap(net) {
        const map = $('rt-map');
        const layout = rtLayout(net.devices || []);
        RT.layout = layout;
        map.replaceChildren();
        map.setAttribute('viewBox', `0 0 ${layout.width} ${layout.height}`);
        // Fit the card when the drawing stays readable (70 % or more), otherwise scroll at 70 %.
        const scroller = map.parentElement;
        const available = scroller.clientWidth || layout.width;
        map.style.width = `${Math.max(available, Math.round(layout.width * 0.7))}px`;
        $('rt-empty').classList.toggle('d-none', (net.devices || []).length > 0);
        const defs = svg('defs', {}, map);
        const marker = svg('marker', {id: 'rt-arrow', viewBox: '0 0 10 10', refX: '9', refY: '5', markerWidth: '6',
                                      markerHeight: '6', orient: 'auto-start-reverse'}, defs);
        svg('path', {d: 'M0 0L10 5L0 10z', class: 'rt-arrow'}, marker);
        const pattern = svg('pattern', {id: 'rt-grid', width: '40', height: '40', patternUnits: 'userSpaceOnUse'}, defs);
        svg('path', {d: 'M40 0H0V40', class: 'rt-gridline'}, pattern);
        svg('rect', {x: 0, y: 0, width: layout.width, height: layout.height, fill: 'url(#rt-grid)'}, map);

        const gatewayByAddress = new Map((net.gateways || []).map(g => [g.gateway, g]));
        const s = layout.server;
        const server = svg('g', {class: 'rt-server'}, map);
        svg('rect', {x: s.x - s.w / 2, y: s.y - s.h / 2, width: s.w, height: s.h, rx: 8}, server);
        svg('text', {x: s.x, y: s.y - 3, 'text-anchor': 'middle', class: 'rt-server-title'}, server, 'IoT server · MQTT broker');
        svg('text', {x: s.x, y: s.y + 13, 'text-anchor': 'middle', class: 'rt-server-sub'}, server, 'data · commands · Routing tab');
        for (const g of layout.gateways) {
            const p = layout.positions.get(g);
            const online = (gatewayByAddress.get(g) || {}).online;
            svg('path', {d: mqttPath(layout, g), class: 'rt-mqtt-line' + (online ? '' : ' down')}, map);
        }
        if (layout.noRouteY !== null) {
            svg('line', {x1: 20, x2: layout.width - 20, y1: layout.noRouteY, y2: layout.noRouteY, class: 'rt-divider'}, map);
            svg('text', {x: 24, y: layout.noRouteY + 14, class: 'rt-row-label'}, map, 'No path to a gateway yet');
        }
        const links = svg('g', {class: 'rt-links'}, map);
        for (const link of net.links || []) {
            if (link.kind !== 'neighbour') continue;
            const a = layout.positions.get(link.from), b = layout.positions.get(link.to);
            if (a && b) svg('line', {x1: a.x, y1: a.y, x2: b.x, y2: b.y, class: 'rt-neighbour' + (link.active ? '' : ' inactive')}, links);
        }
        for (const [child, parent] of layout.parents) {
            const a = layout.positions.get(child), b = layout.positions.get(parent);
            if (!a || !b || a.depth === null) continue;
            const start = edgePoint(a, b), end = edgePoint(b, a);
            svg('line', {x1: start.x, y1: start.y, x2: end.x, y2: end.y, class: 'rt-parent', 'marker-end': 'url(#rt-arrow)'}, links);
        }
        const alarmed = new Set((net.alarms || []).map(a => a.address));
        const nodes = svg('g', {class: 'rt-nodes'}, map);
        for (const [address, p] of layout.positions) drawNode(nodes, address, p, layout.compact, alarmed.has(address));
        svg('g', {id: 'rt-marks'}, map);
        svg('g', {id: 'rt-anim'}, map);
        if (!RT.centred && scroller.scrollWidth > scroller.clientWidth) {
            // First drawing: bring the gateways and the server into view.
            const scale = map.getBoundingClientRect().width / layout.width;
            scroller.scrollLeft = Math.max(0, layout.server.x * scale - scroller.clientWidth / 2);
            RT.centred = true;
        }
    }

    function mqttPath(layout, gateway) {
        const p = layout.positions.get(gateway), s = layout.server;
        const top = p.y - p.h / 2, bottom = s.y + s.h / 2;
        const mid = (top + bottom) / 2;
        return `M${p.x} ${top} C${p.x} ${mid} ${s.x} ${mid} ${s.x} ${bottom}`;
    }

    function edgePoint(from, to) {
        const dx = to.x - from.x, dy = to.y - from.y;
        if (!dx && !dy) return {x: from.x, y: from.y};
        const sx = (from.w / 2 + 3) / Math.abs(dx || 1e-9), sy = (from.h / 2 + 3) / Math.abs(dy || 1e-9);
        const k = Math.min(sx, sy, 1);
        return {x: from.x + dx * k, y: from.y + dy * k};
    }

    function drawNode(parent, address, p, compact, alarmed) {
        const d = p.device;
        const role = d.role || 'unknown';
        const dot = compact && (role === 'sensor' || role === 'unknown');
        const g = svg('g', {class: `rt-node role-${role} state-${d.state}` + (RT.selected === address ? ' selected' : ''),
                            tabindex: '0', role: 'button', 'data-address': address,
                            'aria-label': `${rtNodeLabel(d)}, ${role}, ${RT_STATE_LABELS[d.state] || d.state}`}, parent);
        svg('title', {}, g, `${rtNodeLabel(d)} · ${RT_STATE_LABELS[d.state] || d.state}` +
            (d.rank !== undefined && d.rank !== 255 ? ` · rank ${d.rank}` : '') +
            (d.age_s !== null && d.age_s !== undefined ? ` · ${rtFormatAge(d.age_s)}` : ''));
        if (dot) {
            svg('circle', {cx: p.x, cy: p.y, r: p.w / 2, class: 'rt-shape'}, g);
            svg('text', {x: p.x, y: p.y + 3.5, 'text-anchor': 'middle', class: 'rt-dot-label'}, g, String(address));
        } else {
            svg('rect', {x: p.x - p.w / 2, y: p.y - p.h / 2, width: p.w, height: p.h, rx: 7, class: 'rt-shape'}, g);
            svg('text', {x: p.x, y: p.y - 2, 'text-anchor': 'middle', class: 'rt-label'}, g, rtNodeLabel(d));
            let sub;
            if (role === 'gateway') sub = d.state === 'ok' ? 'rank 0' : 'offline';
            else if (d.state === 'orphaned') sub = 'no parent';
            else if (d.state === 'silent' || d.state === 'unknown') sub = (RT_STATE_LABELS[d.state] || d.state).toLowerCase();
            else sub = d.rank !== undefined && d.rank !== 255 ? `rank ${d.rank}` : 'rank ?';
            svg('text', {x: p.x, y: p.y + 12, 'text-anchor': 'middle', class: 'rt-sub'}, g, sub);
            const children = d.counters && d.counters.children;
            if (role === 'router' && children) {
                const label = `${children} child${children === 1 ? '' : 'ren'}`;
                const w = label.length * 6 + 12;
                const pill = svg('g', {class: 'rt-pill'}, g);
                svg('rect', {x: p.x + p.w / 2 + 5, y: p.y - 8, width: w, height: 16, rx: 8}, pill);
                svg('text', {x: p.x + p.w / 2 + 5 + w / 2, y: p.y + 3.5, 'text-anchor': 'middle'}, pill, label);
            }
        }
        if (alarmed) svg('circle', {cx: p.x + p.w / 2 - 2, cy: p.y - p.h / 2 + 2, r: 5, class: 'rt-alarm-dot'}, g);
        g.addEventListener('click', () => select(address));
        g.addEventListener('keydown', event => { if (event.key === 'Enter' || event.key === ' ') { event.preventDefault(); select(address); } });
    }

    function renderAlarms(alarms) {
        $('rt-alarm-count').textContent = alarms.length;
        $('rt-alarm-count').classList.toggle('bg-danger', alarms.length > 0);
        const list = $('rt-alarms');
        if (!alarms.length) {
            list.innerHTML = safeHtml`<div class="status-note p-2">No open alarms.</div>`;
            return;
        }
        const now = RT.network.generated_at;
        list.innerHTML = alarms.map(a => safeHtml`
            <button type="button" class="rt-alarm" data-address="${a.address}">
                <span class="rt-alarm-kind">${RT_ALARM_LABELS[a.kind] || a.kind}</span>
                <span class="rt-alarm-node">${a.kind === 'gateway_offline' ? 'GW' : 'Node'} ${a.address}</span>
                <span class="rt-alarm-detail">${a.detail} · since ${rtFormatAge(now - a.raised)}</span>
            </button>`).join('');
        list.querySelectorAll('.rt-alarm').forEach(b => b.addEventListener('click', () => select(Number(b.dataset.address))));
    }

    function renderTraffic() {
        const body = $('rt-traffic');
        const onlySelected = $('rt-filter-selected').checked && RT.selected !== null;
        const rows = RT.traffic.filter(r => !onlySelected ||
            [r.origin, r.peer, r.target, r.gateway].includes(RT.selected)).slice(-200).reverse();
        if (!rows.length) {
            body.innerHTML = safeHtml`<tr><td colspan="9" class="status-note">No radio events recorded yet.</td></tr>`;
            return;
        }
        body.innerHTML = rows.map((r, i) => {
            const [label, cls, detail] = rtDescribe(r);
            const time = new Date(r.at_ms).toLocaleTimeString();
            return safeHtml`<tr class="rt-row" data-index="${i}">
                <td>${time}</td><td>GW ${r.gateway}</td><td><span class="rt-event ${cls}">${label}</span></td>
                <td><span class="rt-type t-${RT_TYPE_CLASS[r.type_name] || 'data'}">${r.type_name}</span></td>
                <td>${r.origin}</td><td>${r.sequence}</td><td>${r.peer === RT_BROADCAST ? 'broadcast' : r.peer}</td>
                <td>${r.hops ?? '—'}</td><td>${detail}</td></tr>`;
        }).join('');
        body.querySelectorAll('.rt-row').forEach(tr => tr.addEventListener('click', () => {
            body.querySelectorAll('.rt-row.active').forEach(x => x.classList.remove('active'));
            tr.classList.add('active');
            renderFrame(rows[Number(tr.dataset.index)]);
            RT.framePinned = true;
        }));
    }

    function renderFrame(record) {
        RT.frame = record;
        const gateway = (RT.network && RT.network.gateways || []).find(g => g.gateway === record.gateway);
        const f = rtFrameFields(record, gateway);
        $('rt-frame-chip').innerHTML = safeHtml`<span class="rt-type t-${RT_TYPE_CLASS[f.type] || 'data'}">${f.type}</span>`;
        const row = ([name, value, bytes, scope]) => fragment`<tr><th>${name}${scope ? fragment`<span class="rt-scope">${scope}</span>` : ''}</th>
            <td>${value}</td><td class="rt-bytes">${bytes}</td></tr>`;
        $('rt-frame').innerHTML = safeHtml`<table class="rt-frame-table"><tbody>
            <tr class="grp"><th colspan="3">Primary header · 14 bytes</th></tr>${joinFragments(f.header.map(row))}
            <tr class="grp"><th colspan="3">Security header</th></tr>${joinFragments(f.security.map(r => row([r[0], r[1], r[2], ''])))}
            <tr class="grp"><th colspan="3">Payload</th></tr><tr><td colspan="2">Application envelope (AES-128-CBC)</td><td class="rt-bytes">≤ 223 B</td></tr>
            <tr><td colspan="2">CRC-8 over the whole frame</td><td class="rt-bytes">1 B</td></tr>
            </tbody></table><p class="rt-frame-sum">${f.summary}</p>`;
    }

    function renderInspectorEmpty() {
        $('rt-inspector').innerHTML = safeHtml`<div class="status-note">Select a device on the map, an alarm or a traffic row.</div>`;
    }

    async function loadInspector(address) {
        const company = getSelectedCompany(), region = getSelectedRegion();
        try {
            const response = await fetch(`/api/routing/node/${address}?` + new URLSearchParams({company, region}));
            if (RT.selected !== address) return;
            if (!response.ok) { renderInspectorEmpty(); return; }
            renderInspector(await response.json());
        } catch (error) { console.warn('Routing inspector unavailable', error); }
    }

    function renderInspector(detail) {
        const d = detail.device;
        const c = d.counters || {};
        const net = RT.network;
        const gateway = d.role === 'gateway' ? (net.gateways || []).find(g => g.gateway === d.address) : null;
        const kv = (name, value) => fragment`<div class="rt-kv"><span>${name}</span><b>${value ?? '—'}</b></div>`;
        const link = address => address ? fragment`<a href="#" class="rt-link" data-address="${address}">${address}</a>` : '—';
        const pct = v => v === null || v === undefined ? '—' : `${(v * 100).toFixed(1)} %`;
        let body;
        if (gateway) {
            const hb = gateway.heartbeat || {};
            body = fragment`
                ${kv('Air rate', gateway.air_rate ? `${gateway.air_rate / 1000} kbps` : '—')}
                ${kv('Hop limit · beacon', `${gateway.hop_limit ?? '—'} · ${gateway.beacon_s ?? '—'} s`)}
                ${kv('Network ID', gateway.network ? `0x${gateway.network.toString(16).toUpperCase()}` : '—')}
                ${kv('Reverse routes', gateway.route_count)}
                ${kv('Command queue', gateway.queue_depth)}
                ${kv('Uplink', hb.transport)}
                ${kv('Flash outbox', hb.outbox_pending || hb.outbox_dropped
                    ? `${hb.outbox_pending} waiting · ${hb.outbox_dropped} dropped` : 'empty')}
                ${kv('Uptime', gateway.uptime_s ? `${(gateway.uptime_s / 3600).toFixed(1)} h` : '—')}
                ${kv('Topology', rtFormatAge(gateway.last_topology ? net.generated_at - gateway.last_topology : null))}
                ${kv('Heartbeat', rtFormatAge(gateway.last_heartbeat ? net.generated_at - gateway.last_heartbeat : null))}
                ${kv('MQTT presence', gateway.presence
                    ? `${gateway.presence} · ${rtFormatAge(net.generated_at - gateway.presence_at)}` : '—')}
                ${kv('Traffic records lost', gateway.lost_records ?? 0)}`;
        } else {
            body = fragment`
                <div class="rt-kv"><span>Parent</span><b>${link(d.parent)} · rank ${d.rank === 255 ? '—' : d.rank}</b></div>
                ${kv('Gateway', d.gateway || '—')}
                ${kv('Last heard', rtFormatAge(d.age_s))}
                ${kv('Report period', d.report_s ? `${Math.round(d.report_s / 60)} min` : 'not known yet')}
                ${kv('Battery', d.battery ? `${d.battery.toFixed(2)} V` : '—')}
                ${kv('Radio hops (last)', d.last_hops)}
                ${kv('Delivery', `${pct(d.delivery_ratio)} · ${d.delivered} received, ${d.missing} lost`)}
                ${kv('Duplicates · reboot jumps', `${d.duplicates} · ${d.reboot_jumps}`)}
                ${kv('Frames sent · retries', `${c.frames_sent ?? '—'} · ${c.retries ?? '—'}`)}
                ${kv('Failed hops · dropped', `${c.transaction_failures ?? '—'} · ${c.dropped ?? '—'}`)}
                ${d.role === 'router' ? kv('Forwarded · queue peak', `${c.forwarded ?? '—'} · ${c.queue_peak ?? '—'} / 20`) : ''}
                ${kv('Neighbours · parent changes', `${c.neighbours ?? '—'} · ${c.parent_changes ?? '—'}`)}`;
        }
        const children = detail.children.length
            ? fragment`<div class="rt-sect"><h6>Children</h6><div class="rt-chips">${joinFragments(detail.children.map(link))}</div></div>` : '';
        const history = detail.parent_history.length
            ? fragment`<div class="rt-sect"><h6>Parent history</h6>${joinFragments(detail.parent_history.slice(0, 6).map(h =>
                fragment`<div class="rt-kv"><span>${rtFormatAge(net.generated_at - h.at)}</span><b>${h.parent ? `parent ${h.parent}, rank ${h.rank}` : 'no parent'}</b></div>`))}</div>` : '';
        const alarms = detail.alarms.filter(a => !a.cleared);
        const alarmHtml = alarms.length
            ? fragment`<div class="rt-sect"><h6>Open alarms</h6>${joinFragments(alarms.map(a =>
                fragment`<div class="rt-kv bad"><span>${RT_ALARM_LABELS[a.kind] || a.kind}</span><b>${a.detail}</b></div>`))}</div>` : '';
        $('rt-inspector').innerHTML = safeHtml`
            <div class="rt-insp-head">
                <span class="rt-insp-title role-${d.role}">${rtNodeLabel(d)}</span>
                <span class="rt-state state-${d.state}">${RT_STATE_LABELS[d.state] || d.state}</span>
                <span class="status-note">${d.role}</span>
            </div>${body}${children}${history}${alarmHtml}`;
        $('rt-inspector').querySelectorAll('.rt-link').forEach(a => a.addEventListener('click', event => {
            event.preventDefault(); select(Number(a.dataset.address));
        }));
        // A newly selected device shows its latest frame; a row the user clicked stays until the next selection.
        const last = (detail.traffic || []).slice(-1)[0];
        if (last && RT.frameFor !== d.address && !RT.framePinned) { renderFrame(last); RT.frameFor = d.address; }
    }

    function select(address) {
        RT.selected = RT.selected === address ? null : address;
        RT.framePinned = false;
        RT.frameFor = null;
        document.querySelectorAll('#rt-map .rt-node').forEach(n =>
            n.classList.toggle('selected', Number(n.dataset.address) === RT.selected));
        if (RT.selected === null) renderInspectorEmpty(); else loadInspector(RT.selected);
        renderTraffic();
    }

    function setLive(live, label) {
        $('rt-live').classList.toggle('on', live);
        $('rt-live-label').textContent = label;
    }

    // ------------------------------------------------------------------ animation
    function pointOf(address) {
        const p = RT.layout && RT.layout.positions.get(address);
        return p ? {x: p.x, y: p.y} : null;
    }

    function animateAlong(points, cls, msPerHop) {
        const layer = $('rt-anim');
        if (!layer || points.length < 2 || reduceMotion) return Promise.resolve();
        const trail = svg('polyline', {class: `rt-trail t-${cls}`, points: `${points[0].x},${points[0].y}`}, layer);
        const dot = svg('circle', {class: `rt-dot t-${cls}`, r: 6, cx: points[0].x, cy: points[0].y}, layer);
        const total = msPerHop * (points.length - 1);
        return new Promise(resolve => {
            const start = performance.now();
            const finish = () => { trail.remove(); dot.remove(); resolve(); };
            const step = now => {
                try {
                    // A frame timestamp can precede `start` slightly: clamp, never index points[-1].
                    const t = Math.min(1, Math.max(0, (now - start) / total));
                    const f = t * (points.length - 1), i = Math.min(points.length - 2, Math.floor(f)), u = f - i;
                    const ease = u < 0.5 ? 2 * u * u : 1 - Math.pow(-2 * u + 2, 2) / 2;
                    const x = points[i].x + (points[i + 1].x - points[i].x) * ease;
                    const y = points[i].y + (points[i + 1].y - points[i].y) * ease;
                    dot.setAttribute('cx', x); dot.setAttribute('cy', y);
                    trail.setAttribute('points', points.slice(0, i + 1).map(p => `${p.x},${p.y}`).join(' ') + ` ${x},${y}`);
                    if (t < 1) requestAnimationFrame(step); else finish();
                } catch (error) {
                    finish(); // an animation must always release its slot
                }
            };
            requestAnimationFrame(step);
        });
    }

    function ring(address, cls) {
        const p = pointOf(address), layer = $('rt-anim');
        if (!p || !layer || reduceMotion) return;
        const c = svg('circle', {class: `rt-ring t-${cls}`, cx: p.x, cy: p.y, r: 10}, layer);
        const start = performance.now();
        const step = now => {
            const t = Math.min(1, Math.max(0, (now - start) / 900));
            c.setAttribute('r', 10 + 60 * t); c.setAttribute('opacity', String(1 - t));
            if (t < 1) requestAnimationFrame(step); else c.remove();
        };
        requestAnimationFrame(step);
    }

    function mark(a, b, cls, label) {
        const layer = $('rt-marks'), pa = pointOf(a), pb = b !== undefined ? pointOf(b) : null;
        if (!layer || !pa) return;
        const x = pb ? (pa.x + pb.x) / 2 : pa.x + 22, y = pb ? (pa.y + pb.y) / 2 : pa.y - 26;
        const g = svg('g', {class: `rt-mark ${cls}`}, layer);
        svg('path', {d: `M${x - 6} ${y - 6}l12 12M${x + 6} ${y - 6}l-12 12`}, g);
        if (label) svg('text', {x: x + 10, y: y + 4}, g, label);
        setTimeout(() => g.remove(), 6000);
    }

    function mqttPoints(gateway, up) {
        const layout = RT.layout, p = layout && layout.positions.get(gateway);
        if (!p) return [];
        const s = layout.server, pts = [];
        const top = p.y - p.h / 2, bottom = s.y + s.h / 2, mid = (top + bottom) / 2;
        for (let i = 0; i <= 12; i++) {   // the same cubic as the drawn MQTT line
            const t = i / 12, u = 1 - t;
            pts.push({x: u * u * u * p.x + 3 * u * u * t * p.x + 3 * u * t * t * s.x + t * t * t * s.x,
                      y: u * u * u * top + 3 * u * u * t * mid + 3 * u * t * t * mid + t * t * t * bottom});
        }
        return up ? pts : pts.reverse();
    }

    async function play(record, msPerHop = 650) {
        if (!RT.layout || !RT.visible) return;
        if (RT.active >= RT_MAX_ANIMATIONS) { RT.skipped++; updateSkipped(); return; }
        const layout = RT.layout;
        const isGateway = a => layout.gateways.includes(a);
        const cls = RT_TYPE_CLASS[record.type_name] || 'data';
        const points = list => list.map(pointOf).filter(Boolean);
        RT.active++;
        try {
            if (record.kind_name === 'delivered') {
                const path = rtUplinkPath(layout.parents, record.origin, record.gateway, isGateway);
                await animateAlong(points(path), cls, msPerHop);
                ring(record.gateway, 'ack');
                await animateAlong(mqttPoints(record.gateway, true), 'mqtt', msPerHop / 12);
            } else if (record.kind_name === 'sent' && record.type_name === 'CMD') {
                await animateAlong(mqttPoints(record.gateway, false), 'mqtt', msPerHop / 12);
                if (record.target === RT_BROADCAST) { ring(record.gateway, 'cmd'); return; }
                const path = rtDownlinkPath(layout.parents, record.gateway, record.target || record.peer, isGateway);
                await animateAlong(points(path), 'cmd', msPerHop);
                ring(record.target || record.peer, 'ack');
            } else if (record.kind_name === 'flood_sent') {
                ring(record.gateway, 'cmd');
            } else if (record.kind_name === 'hop_failed') {
                mark(record.gateway, record.peer, 'bad', 'no ACK');
            } else if (record.kind_name === 'dropped' || record.kind_name === 'expired') {
                mark(record.gateway, undefined, 'bad', record.reason_name || record.kind_name);
            } else if (record.kind_name === 'duplicate') {
                mark(record.gateway, record.peer, 'muted', 'duplicate');
            }
        } finally {
            RT.active--;
        }
    }

    function updateSkipped() {
        $('rt-skipped').textContent = RT.skipped ? `${RT.skipped} animations skipped (heavy traffic)` : '';
    }

    // ------------------------------------------------------------------ replay
    async function startReplay() {
        stopReplay();
        const company = getSelectedCompany(), region = getSelectedRegion();
        const since = Date.now() - 3600 * 1000;
        const response = await fetch('/api/routing/traffic?' + new URLSearchParams({company, region, since_ms: since, limit: '5000'}));
        if (!response.ok) return;
        const records = ((await response.json()).records || []).filter(r =>
            ['delivered', 'sent', 'flood_sent', 'hop_failed', 'dropped', 'expired', 'duplicate'].includes(r.kind_name));
        if (!records.length) { showToast('No radio traffic in the last hour.', 'info'); return; }
        const speed = Number($('rt-speed').value) || 30;
        const t0 = records[0].at_ms, span = Math.max(1, records[records.length - 1].at_ms - t0);
        RT.replay = {timers: [], records};
        $('rt-replay-bar').classList.remove('d-none');
        records.forEach((r, i) => {
            const delay = (r.at_ms - t0) / speed;
            RT.replay.timers.push(setTimeout(() => {
                play(r, 450);
                $('rt-replay-progress').style.width = `${((r.at_ms - t0) / span) * 100}%`;
                $('rt-replay-label').textContent = `${new Date(r.at_ms).toLocaleTimeString()} · ${i + 1} / ${records.length}`;
                if (i === records.length - 1) RT.replay.timers.push(setTimeout(stopReplay, 1500));
            }, delay));
        });
        $('rt-replay-label').textContent = `Replaying ${records.length} events at ${speed}×`;
        setLive(false, 'Replay');
    }

    function stopReplay() {
        if (!RT.replay) return;
        RT.replay.timers.forEach(clearTimeout);
        RT.replay = null;
        $('rt-replay-bar').classList.add('d-none');
        setLive(!RT.paused, RT.paused ? 'Paused' : 'Live');
    }

    // ------------------------------------------------------------------ live events
    socket.on('routing_traffic', data => {
        if (!scopeMatches(data) || !Array.isArray(data.records)) return;
        RT.traffic.push(...data.records);
        if (RT.traffic.length > 600) RT.traffic.splice(0, RT.traffic.length - 600);
        if (RT.visible) renderTraffic();
        if (!RT.paused && !RT.replay) {
            const base = data.records[0] ? data.records[0].at_ms : 0;
            data.records.forEach(r => setTimeout(() => play(r), Math.min(4000, Math.max(0, r.at_ms - base))));
        }
    });
    socket.on('routing_update', data => { if (scopeMatches(data) && RT.visible) scheduleReload(); });
    socket.on('routing_alarm', data => {
        if (!scopeMatches(data)) return;
        (data.raised || []).forEach(a => showToast(`${RT_ALARM_LABELS[a.kind] || a.kind}: ${a.kind === 'gateway_offline' ? 'gateway' : 'node'} ${a.address}`, 'warning'));
        if (RT.visible) scheduleReload();
    });

    function activate() {
        RT.visible = true;
        loadNetwork();
        loadTraffic();
        clearInterval(RT.poll);
        RT.poll = setInterval(loadNetwork, 30000); // ages and late/silent states move with the clock
    }

    function deactivate() {
        RT.visible = false;
        clearInterval(RT.poll);
        stopReplay();
    }

    /** Called by app.js when the company or region selection changes. */
    window.refreshRoutingView = function () {
        RT.selected = null; RT.frame = null; RT.traffic = []; RT.network = null; RT.centred = false;
        stopReplay();
        if (RT.visible) activate();
    };

    document.addEventListener('DOMContentLoaded', () => {
        const tab = document.querySelector('[data-bs-target="#Routing"]');
        if (!tab) return;
        tab.addEventListener('shown.bs.tab', activate);
        tab.addEventListener('hidden.bs.tab', deactivate);
        $('rt-refresh').addEventListener('click', () => { loadNetwork(); loadTraffic(); });
        $('rt-pause').addEventListener('click', () => {
            RT.paused = !RT.paused;
            $('rt-pause').innerHTML = RT.paused ? safeHtml`<i class="bi bi-play-fill"></i> Resume`
                                                : safeHtml`<i class="bi bi-pause-fill"></i> Pause`;
            setLive(!RT.paused && !RT.replay, RT.replay ? 'Replay' : (RT.paused ? 'Paused' : 'Live'));
        });
        $('rt-replay').addEventListener('click', startReplay);
        $('rt-replay-stop').addEventListener('click', stopReplay);
        $('rt-filter-selected').addEventListener('change', renderTraffic);
        if (document.getElementById('Routing').classList.contains('active')) activate();
    });
})();
