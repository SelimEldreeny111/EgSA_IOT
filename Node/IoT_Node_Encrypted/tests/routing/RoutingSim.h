/**
 * @file RoutingSim.h
 * @brief Discrete-event LoRa network simulator around the real Routing::Engine.
 *
 * One shared channel: a frame occupies the air for the engine's airtime model.
 * A receiver gets it only if it is powered and listening, not transmitting
 * itself (half duplex), not hit by another overlapping frame from a sender it
 * can hear (collision), and the link's loss draw passes. Listen-before-talk
 * sees a frame only after lbtDelayMs, as the E32 outputs bytes late.
 */
#ifndef WIOT_ROUTING_SIM_H
#define WIOT_ROUTING_SIM_H

#include "../../src/routing/RoutingEngine.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace Sim {

using Routing::Delivery;
using Routing::Event;
using Routing::EventKind;
using Routing::MessageType;
using Routing::Role;

struct Network;

struct Record {
    uint32_t id;
    uint16_t origin;
    MessageType type;
    uint32_t createdMs;
    uint32_t deliveredMs = 0;
    int deliveries = 0;
    uint8_t hops = 0;
};

class Host : public Routing::Host {
public:
    Host(Network& net, size_t index) : net_(net), index_(index) {}
    uint32_t random32() override;
    bool radioReady() override;
    bool radioTransmit(const uint8_t* frame, size_t length) override;
    void deliver(const Delivery& d) override;
    bool canAcceptUplink(MessageType, uint16_t) override { return true; }
    uint32_t loadCounterReservation(uint8_t space) override;
    bool saveCounterReservation(uint8_t space, uint32_t value) override;
    void event(const Event& e) override;

private:
    Network& net_;
    size_t index_;
};

struct Node {
    uint16_t address;
    Role role;
    Routing::Config config;
    std::unique_ptr<Host> host;
    std::unique_ptr<Routing::Engine> engine;
    bool powered = true;
    uint32_t storage[2] = {0, 0}; ///< survives reboots (EEPROM image)
    uint32_t storageWrites = 0;   ///< EEPROM writes (flash sector erases on the STM32)
    std::vector<std::pair<uint16_t, uint16_t>> deliveredHere; ///< (origin, sequence) delivered at this node
    double x = 0, y = 0;
    uint32_t statusPeriodMs = 0;  ///< 0 = no automatic reports
    uint32_t dataPeriodMs = 0;
    size_t dataBytes = 177;       ///< typical system telemetry envelope (one frame)
    uint32_t nextStatusMs = 0;
    uint32_t nextDataMs = 0;
    bool autoReplyCommands = true;
    std::vector<Delivery> received;     ///< commands delivered to this node
    std::vector<std::vector<uint8_t>> receivedPayloads;
    std::map<EventKind, int> events;
    /// (origin, sequence) -> neighbours a duplicate came from; two or more means a loop.
    std::map<std::pair<uint16_t, uint16_t>, std::set<uint16_t>> duplicateFrom;
};

struct Transmission {
    size_t from;
    uint32_t start, end;
    std::vector<uint8_t> bytes;
    uint64_t id = 0;
    bool processed = false;
};

struct Network {
    uint32_t now = 0;
    std::mt19937 rng{12345};
    uint32_t lbtDelayMs = 200;     ///< E32 outputs received bytes after the first sub-packet
    double defaultLoss = 0.0;
    bool trace = false;
    std::vector<std::unique_ptr<Node>> nodes;
    std::map<std::pair<size_t, size_t>, double> links; ///< symmetric, value = loss probability
    std::vector<Transmission> air; ///< active and recently finished frames
    uint64_t txCounter = 0;
    std::map<uint32_t, Record> records;
    uint32_t nextId = 1;
    uint64_t collisions = 0, halfDuplexLosses = 0, randomLosses = 0, sleepingLosses = 0, framesOnAir = 0;
    uint64_t airtimeMs = 0;
    std::function<bool(size_t from, const uint8_t* frame, size_t length)> dropFilter; ///< fault injection
    /// Receiver-side filter: true = the radio of node @p to received the frame but its engine never sees it
    /// (the firmware's bench neighbour filter).
    std::function<bool(size_t to, const uint8_t* frame, size_t length)> receiveFilter;
    std::vector<std::string> log;

    size_t add(uint16_t address, Role role, Routing::Config base)
    {
        auto node = std::unique_ptr<Node>(new Node());
        node->address = address;
        node->role = role;
        node->config = base;
        node->config.address = address;
        node->config.role = role;
        const size_t index = nodes.size();
        node->host.reset(new Host(*this, index));
        nodes.push_back(std::move(node));
        return index;
    }

    size_t indexOf(uint16_t address) const
    {
        for (size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i]->address == address) return i;
        return SIZE_MAX;
    }
    Node& node(uint16_t address) { return *nodes[indexOf(address)]; }
    Routing::Engine& engine(uint16_t address) { return *node(address).engine; }

    void link(uint16_t a, uint16_t b, double loss = -1.0)
    {
        const size_t i = indexOf(a), j = indexOf(b);
        const double value = loss < 0 ? defaultLoss : loss;
        links[{std::min(i, j), std::max(i, j)}] = value;
    }
    void unlink(uint16_t a, uint16_t b)
    {
        const size_t i = indexOf(a), j = indexOf(b);
        links.erase({std::min(i, j), std::max(i, j)});
    }
    bool linked(size_t i, size_t j) const { return i != j && links.count({std::min(i, j), std::max(i, j)}) != 0; }
    double loss(size_t i, size_t j) const { return links.at({std::min(i, j), std::max(i, j)}); }
    void setLoss(uint16_t a, uint16_t b, double value)
    {
        const size_t i = indexOf(a), j = indexOf(b);
        links[{std::min(i, j), std::max(i, j)}] = value;
    }

    /** @brief Wake from Standby with the word kept in the RTC backup register (sleeping leaf). */
    void powerOnWarm(uint16_t address, const Routing::WarmState& warm)
    {
        Node& n = node(address);
        n.powered = true;
        n.engine.reset(new Routing::Engine(n.config, *n.host));
        n.engine->begin(now, warm);
    }
    void powerOn(uint16_t address)
    {
        Node& n = node(address);
        n.powered = true;
        n.engine.reset(new Routing::Engine(n.config, *n.host));
        n.engine->begin(now);
    }
    void powerOff(uint16_t address)
    {
        Node& n = node(address);
        n.powered = false;
        n.engine.reset();
    }
    void startAll(uint32_t spreadMs)
    {
        for (auto& n : nodes) {
            n->powered = true;
            n->engine.reset(new Routing::Engine(n->config, *n->host));
        }
        // Nodes are switched on one after another during installation.
        std::vector<std::pair<uint32_t, size_t>> order;
        for (size_t i = 0; i < nodes.size(); ++i)
            order.push_back({spreadMs ? static_cast<uint32_t>(rng() % spreadMs) : 0U, i});
        std::sort(order.begin(), order.end());
        for (auto& o : order) pendingStarts.push_back({now + o.first, o.second});
        for (auto& n : nodes) {
            if (n->statusPeriodMs) n->nextStatusMs = now + spreadMs + static_cast<uint32_t>(rng() % n->statusPeriodMs);
            if (n->dataPeriodMs) n->nextDataMs = now + spreadMs + static_cast<uint32_t>(rng() % n->dataPeriodMs);
        }
    }
    std::vector<std::pair<uint32_t, size_t>> pendingStarts;

    bool transmitting(size_t i) const
    {
        for (const auto& t : air)
            if (t.from == i && static_cast<int32_t>(now - t.start) >= 0 && static_cast<int32_t>(now - t.end) < 0) return true;
        return false;
    }

    bool listening(size_t i) const
    {
        const Node& n = *nodes[i];
        return n.powered && n.engine && n.engine->wantsReceiver(now);
    }

    bool radioReady(size_t i)
    {
        if (transmitting(i)) return false;
        for (const auto& t : air)
            if (t.from != i && linked(t.from, i) && static_cast<int32_t>(now - (t.start + lbtDelayMs)) >= 0 &&
                static_cast<int32_t>(now - t.end) < 0)
                return false;
        return true;
    }

    bool transmit(size_t i, const uint8_t* frame, size_t length)
    {
        if (dropFilter && dropFilter(i, frame, length)) {
            // The frame is sent but nobody receives it.
            Transmission t{i, now, now + nodes[i]->engine->airtimeMs(length), {}};
            t.id = ++txCounter;
            air.push_back(t);
            ++framesOnAir;
            airtimeMs += t.end - t.start;
            return true;
        }
        Transmission t{i, now, now + nodes[i]->engine->airtimeMs(length), std::vector<uint8_t>(frame, frame + length)};
        t.id = ++txCounter;
        air.push_back(t);
        ++framesOnAir;
        airtimeMs += t.end - t.start;
        return true;
    }

    uint32_t newPayload(uint16_t origin, MessageType type, std::vector<uint8_t>& out, size_t length)
    {
        const uint32_t id = nextId++;
        out.assign(length, 0);
        for (size_t k = 0; k < length; ++k) out[k] = static_cast<uint8_t>(rng());
        out[0] = static_cast<uint8_t>(id >> 24);
        out[1] = static_cast<uint8_t>(id >> 16);
        out[2] = static_cast<uint8_t>(id >> 8);
        out[3] = static_cast<uint8_t>(id);
        records[id] = Record{id, origin, type, now};
        return id;
    }

    /** @brief Queue a reading at @p address; returns its record id (0 if refused). */
    uint32_t report(uint16_t address, MessageType type, size_t length)
    {
        Node& n = node(address);
        if (!n.powered || !n.engine) return 0;
        std::vector<uint8_t> payload;
        const uint32_t id = newPayload(address, type, payload, length);
        if (!n.engine->sendUplink(type, payload.data(), payload.size(), now)) {
            records.erase(id);
            ++refusedReports;
            return 0;
        }
        return id;
    }
    uint64_t refusedReports = 0;

    uint32_t command(uint16_t gateway, uint16_t target, uint32_t lifetimeMs = 600000U)
    {
        Node& g = node(gateway);
        std::vector<uint8_t> payload;
        const uint32_t id = newPayload(target, MessageType::Command, payload, 49);
        if (!g.engine->sendDownlink(target, payload.data(), payload.size(), lifetimeMs, now)) {
            records.erase(id);
            return 0;
        }
        return id;
    }

    void onDeliver(size_t index, const Delivery& d)
    {
        Node& n = *nodes[index];
        if (d.length < 4) return;
        const uint32_t id = (static_cast<uint32_t>(d.payload[0]) << 24) | (static_cast<uint32_t>(d.payload[1]) << 16) |
                            (static_cast<uint32_t>(d.payload[2]) << 8) | d.payload[3];
        auto it = records.find(id);
        if (it != records.end()) {
            if (it->second.deliveries++ == 0) {
                it->second.deliveredMs = now;
                it->second.hops = static_cast<uint8_t>(n.config.hopLimit - d.hopCount + 1);
            }
        }
        if (d.type == MessageType::Command) {
            n.received.push_back(d);
            n.receivedPayloads.emplace_back(d.payload, d.payload + d.length);
            if (n.autoReplyCommands && n.role != Role::Gateway) {
                std::vector<uint8_t> reply;
                const uint32_t replyId = newPayload(n.address, MessageType::CommandResult, reply, 65);
                (void)replyId;
                n.engine->sendUplink(MessageType::CommandResult, reply.data(), reply.size(), now);
            }
        }
    }

    void onEvent(size_t index, const Event& e)
    {
        Node& n = *nodes[index];
        ++n.events[e.kind];
        if (e.kind == EventKind::Duplicate) n.duplicateFrom[{e.origin, e.sequence}].insert(e.peer);
        if (e.kind == EventKind::Delivered) n.deliveredHere.push_back({e.origin, e.sequence});
        if (trace) {
            char line[200];
            std::snprintf(line, sizeof line, "t=%8.3f %5u ev=%d type=%d origin=%u seq=%u frag=%u peer=%u value=%u reason=%d",
                          now / 1000.0, n.address, static_cast<int>(e.kind), static_cast<int>(e.type), e.origin,
                          e.sequence, e.fragment, e.peer, e.value, static_cast<int>(e.reason));
            log.emplace_back(line);
        }
    }

    void finishTransmissions()
    {
        for (size_t k = 0; k < air.size(); ++k) {
            if (air[k].processed || static_cast<int32_t>(now - air[k].end) < 0) continue;
            air[k].processed = true;
            const Transmission t = air[k];
            if (t.bytes.empty()) continue; // dropped by fault injection
            for (size_t j = 0; j < nodes.size(); ++j) {
                if (!linked(t.from, j)) continue;
                if (!nodes[j]->powered || !nodes[j]->engine) continue;
                bool hit = false;
                for (const auto& o : air) {
                    if (o.id == t.id || o.from == t.from) continue;
                    if (o.start < t.end && t.start < o.end) {
                        if (o.from == j) { hit = true; ++halfDuplexLosses; break; }
                        if (linked(o.from, j)) { hit = true; ++collisions; break; }
                    }
                }
                if (hit) continue;
                if (!listening(j)) { ++sleepingLosses; continue; }
                std::uniform_real_distribution<double> u(0.0, 1.0);
                if (u(rng) < loss(t.from, j)) { ++randomLosses; continue; }
                if (receiveFilter && receiveFilter(j, t.bytes.data(), t.bytes.size())) continue;
                nodes[j]->engine->onFrame(t.bytes.data(), t.bytes.size(), now);
            }
        }
        // Keep finished frames long enough to detect every overlap with later ones.
        air.erase(std::remove_if(air.begin(), air.end(), [&](const Transmission& t) {
            return t.processed && static_cast<int32_t>(now - t.end) > 10000;
        }), air.end());
    }

    void applicationTick()
    {
        for (auto& n : nodes) {
            if (!n->powered || !n->engine || n->role == Role::Gateway) continue;
            if (n->statusPeriodMs && static_cast<int32_t>(now - n->nextStatusMs) >= 0) {
                report(n->address, MessageType::Status, 65);
                n->nextStatusMs += n->statusPeriodMs;
            }
            if (n->dataPeriodMs && static_cast<int32_t>(now - n->nextDataMs) >= 0) {
                report(n->address, MessageType::Data, n->dataBytes);
                n->nextDataMs += n->dataPeriodMs;
            }
        }
    }

    void run(uint32_t durationMs)
    {
        const uint32_t end = now + durationMs;
        while (static_cast<int32_t>(end - now) > 0) {
            // starts
            for (auto it = pendingStarts.begin(); it != pendingStarts.end();) {
                if (static_cast<int32_t>(now - it->first) >= 0) {
                    nodes[it->second]->engine->begin(now);
                    it = pendingStarts.erase(it);
                } else {
                    ++it;
                }
            }
            finishTransmissions();
            applicationTick();
            for (auto& n : nodes) {
                if (!n->powered || !n->engine || !started(*n)) continue;
                n->engine->poll(now);
            }
            uint32_t next = end;
            auto consider = [&](uint32_t t) {
                if (static_cast<int32_t>(t - now) <= 0) t = now + 1;
                if (static_cast<int32_t>(t - next) < 0) next = t;
            };
            for (size_t i = 0; i < nodes.size(); ++i) {
                Node* n = nodes[i].get();
                if (!n->powered || !n->engine || !started(*n)) continue;
                const uint32_t due = n->engine->nextEventMs(now);
                // Work blocked by a busy channel resumes at that frame's end event.
                if (static_cast<int32_t>(due - now) > 0 || radioReady(i)) consider(due);
                if (n->role != Role::Gateway) {
                    if (n->statusPeriodMs) consider(n->nextStatusMs);
                    if (n->dataPeriodMs) consider(n->nextDataMs);
                }
            }
            for (const auto& t : air) {
                if (t.processed) continue;
                consider(t.end);
                if (static_cast<int32_t>(t.start + lbtDelayMs - now) > 0) consider(t.start + lbtDelayMs);
            }
            for (const auto& s : pendingStarts) consider(s.first);
            now = next;
        }
    }

    bool started(const Node& n) const
    {
        for (const auto& s : pendingStarts)
            if (nodes[s.second].get() == &n) return false;
        return true;
    }

    // ------------------------------------------------------------ helpers
    uint16_t parentOf(uint16_t address) { return engine(address).parentAddress(); }
    int count(uint16_t address, EventKind kind) { return node(address).events[kind]; }
    int countAll(EventKind kind)
    {
        int total = 0;
        for (auto& n : nodes) total += n->events[kind];
        return total;
    }
    void resetCounters()
    {
        for (auto& n : nodes) n->events.clear();
        collisions = halfDuplexLosses = randomLosses = sleepingLosses = framesOnAir = airtimeMs = 0;
    }
};

inline uint32_t Host::random32() { return net_.rng(); }
inline bool Host::radioReady() { return net_.radioReady(index_); }
inline bool Host::radioTransmit(const uint8_t* frame, size_t length) { return net_.transmit(index_, frame, length); }
inline void Host::deliver(const Delivery& d) { net_.onDeliver(index_, d); }
inline uint32_t Host::loadCounterReservation(uint8_t space) { return net_.nodes[index_]->storage[space]; }
inline bool Host::saveCounterReservation(uint8_t space, uint32_t value)
{
    net_.nodes[index_]->storage[space] = value;
    ++net_.nodes[index_]->storageWrites;
    return true;
}
inline void Host::event(const Event& e) { net_.onEvent(index_, e); }

} // namespace Sim

#endif
