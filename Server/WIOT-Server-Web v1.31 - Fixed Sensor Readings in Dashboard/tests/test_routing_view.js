'use strict';
/* Routing tab pure logic (static/js/routing.js): tree layout, hop paths, frame fields. Run: node tests/test_routing_view.js */
const assert = require('node:assert/strict');
const rt = require('../static/js/routing.js');

const device = (address, role, parent, extra = {}) => Object.assign(
    {address, role, parent_effective: parent, state: 'ok', rank: role === 'gateway' ? 0 : 1, counters: {}}, extra);

// GW 7 -> R 101 -> R 104 -> sensors; R 102 -> sensors; one sensor with no path; one parent loop.
const devices = [
    device(7, 'gateway', 0), device(101, 'router', 7), device(102, 'router', 7), device(104, 'router', 101),
    device(1, 'sensor', 104), device(2, 'sensor', 104), device(3, 'sensor', 102),
    device(50, 'sensor', 0, {state: 'orphaned'}),
    device(60, 'sensor', 61), device(61, 'sensor', 60),            // loop, never reaches a gateway
    device(70, 'unknown', 999),                                     // parent not known to the server
];
const layout = rt.rtLayout(devices);
const at = a => layout.positions.get(a);
assert.equal(layout.positions.size, devices.length, 'every device is placed');
assert.ok(at(7).y < at(101).y && at(101).y < at(104).y && at(104).y < at(1).y, 'rows follow the hop depth');
assert.equal(at(101).y, at(102).y, 'siblings share a row');
assert.ok(at(1).x < at(104).x + 1 && at(2).x > at(104).x - 1, 'parent centred over its children');
for (const a of [50, 60, 61, 70]) assert.equal(at(a).depth, null, `${a} sits in the no-route row`);
assert.ok(layout.noRouteY > at(1).y, 'the no-route row is below the tree');
const spots = new Set([...layout.positions.values()].map(p => `${Math.round(p.x)},${Math.round(p.y)}`));
assert.equal(spots.size, devices.length, 'no two devices share a position');
assert.ok(layout.server.y < at(7).y, 'server above the gateways');

// Paths for the traffic animation.
const isGw = a => a === 7;
assert.deepEqual(rt.rtPathUp(layout.parents, 1, isGw), [1, 104, 101, 7]);
assert.equal(rt.rtPathUp(layout.parents, 60, isGw), null, 'a parent loop is not followed');
assert.deepEqual(rt.rtUplinkPath(layout.parents, 60, 7, isGw), [60, 7], 'broken chain is drawn direct');
assert.deepEqual(rt.rtUplinkPath(layout.parents, 7, 7, isGw), [7]);
assert.deepEqual(rt.rtDownlinkPath(layout.parents, 7, 2, isGw), [7, 101, 104, 2]);
assert.deepEqual(rt.rtUplinkPath(layout.parents, 3, 8, isGw), [3, 8], 'recorded by another gateway');

// Twelve leaves under one router are stacked in three sub-rows, not spread over twelve columns.
const wide = [device(7, 'gateway', 0), device(101, 'router', 7)];
for (let i = 11; i <= 22; i++) wide.push(device(i, 'sensor', 101));
const stacked = rt.rtLayout(wide);
const leafX = new Set(), leafY = new Set();
for (let i = 11; i <= 22; i++) { leafX.add(stacked.positions.get(i).x); leafY.add(stacked.positions.get(i).y); }
assert.equal(leafX.size, 4); assert.equal(leafY.size, 3);
// Four leaves: two columns of two.
const four = [device(7, 'gateway', 0), device(101, 'router', 7)];
for (let i = 11; i <= 14; i++) four.push(device(i, 'sensor', 101));
const fourLayout = rt.rtLayout(four);
assert.equal(new Set([11, 12, 13, 14].map(a => fourLayout.positions.get(a).x)).size, 2);

// A 500-device site switches to the compact drawing and stays bounded in width.
const big = [device(7, 'gateway', 0)];
for (let r = 0; r < 15; r++) {
    big.push(device(100 + r, 'router', 7));
    for (let s = 0; s < 32; s++) big.push(device(200 + r * 32 + s, 'sensor', 100 + r));
}
const bigLayout = rt.rtLayout(big);
assert.ok(bigLayout.compact);
assert.equal(bigLayout.positions.size, big.length);
assert.ok(bigLayout.width < 8000, `compact width ${bigLayout.width}`);

// Frame on air and traffic labels.
const deliveredRecord = {kind_name: 'delivered', type: 1, type_name: 'DATA', gateway: 7, origin: 1, peer: 101,
                         sequence: 42, value: 4, hops: 3, target: 0, reason_name: ''};
const frame = rt.rtFrameFields(deliveredRecord, {network: 9});
const field = name => frame.header.find(r => r[0] === name)[1];
assert.equal(field('Source'), '101 · 0x065');
assert.equal(field('Destination'), '7 · 0x007');
assert.equal(field('Final destination'), '0x000 · server');
assert.equal(field('Network ID'), '0x09');
assert.equal(field('Hop count'), '4 left on arrival');
assert.match(frame.summary, /3 radio hops/);
const command = {kind_name: 'sent', type: 2, type_name: 'CMD', gateway: 7, origin: 7, peer: 101, sequence: 5,
                 value: 2, target: 1023, reason_name: ''};
assert.equal(rt.rtFrameFields(command, null).header.find(r => r[0] === 'Source')[1], '7 · 0x007');
assert.deepEqual(rt.rtDescribe(command), ['Sent', 'ok', 'attempt 2, all nodes']);
assert.deepEqual(rt.rtDescribe({kind_name: 'dropped', reason_name: 'queue full'}), ['Dropped', 'bad', 'queue full']);
assert.equal(rt.rtFormatAge(30), '30 s ago');
assert.equal(rt.rtFormatAge(7200), '2.0 h ago');
assert.equal(rt.rtNodeLabel({address: 101, role: 'router'}), 'R 101');
console.log('PASS routing view: layout, paths, compact mode, frame fields');
