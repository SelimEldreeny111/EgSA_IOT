/** @file RoutingEngine.cpp @brief WIOT LoRa routing core (design sections 5 and 6). */
#include "RoutingEngine.h"

#include <string.h>

namespace Routing {

namespace {

bool due(uint32_t now, uint32_t at) { return static_cast<int32_t>(now - at) >= 0; }

bool isUplinkType(MessageType type)
{
    return type == MessageType::Data || type == MessageType::Status || type == MessageType::CommandResult;
}

uint8_t fragmentOf(const FrameHeader& h, const uint8_t* payload)
{
    return (h.fragmented && payload != nullptr) ? payload[0] : 0xFFU;
}

uint8_t kindOf(MessageType type) { return type == MessageType::Command ? 1U : 0U; }

uint16_t getU16(const uint8_t* in) { return static_cast<uint16_t>((in[0] << 8) | in[1]); }

void putU16(uint8_t* out, uint16_t value)
{
    out[0] = static_cast<uint8_t>(value >> 8);
    out[1] = static_cast<uint8_t>(value);
}

void putU32(uint8_t* out, uint32_t value)
{
    out[0] = static_cast<uint8_t>(value >> 24);
    out[1] = static_cast<uint8_t>(value >> 16);
    out[2] = static_cast<uint8_t>(value >> 8);
    out[3] = static_cast<uint8_t>(value);
}

uint8_t bits4(uint8_t value)
{
    value &= 0x0FU;
    return static_cast<uint8_t>((value & 1U) + ((value >> 1) & 1U) + ((value >> 2) & 1U) + ((value >> 3) & 1U));
}

/** Earliest of @p current and @p candidate, both relative to now (wrap safe). */
void earliest(uint32_t now, uint32_t candidate, uint32_t& current)
{
    const uint32_t c = due(now, candidate) ? 0U : candidate - now;
    const uint32_t k = due(now, current) ? 0U : current - now;
    if (c < k) current = now + c;
}

constexpr size_t kBeaconPayloadLength = 11U;
constexpr uint8_t kBeaconFlagUtcValid = 0x01U;
constexpr uint8_t kBeaconFlagAccepting = 0x02U;

} // namespace

Engine::Engine(const Config& config, Host& host) : config_(config), host_(host)
{
    if (config_.hopLimit > kMaxHopCount) config_.hopLimit = kMaxHopCount;
    if (config_.attemptsPerNeighbour == 0U) config_.attemptsPerNeighbour = 1U;
    if (config_.candidateRounds == 0U) config_.candidateRounds = 1U;
    if (config_.missedBeaconsInactive == 0U) config_.missedBeaconsInactive = 1U;
}

uint32_t packWarmState(const WarmState& state)
{
    const bool parent = state.parent != 0U && state.parent <= kAddressMask && state.parentRank < kMaxHopCount;
    const uint32_t data = (parent ? state.parent : 0U) |
                          (static_cast<uint32_t>(parent ? state.parentRank : 7U) << 10) |
                          (static_cast<uint32_t>(state.counterLow & 0x7FU) << 13);
    // CRC-12 (polynomial 0x80F) over the 20 data bits, seeded so that all-zero
    // data never packs to 0: every single-bit and every burst error up to 12 bits
    // is detected.
    uint32_t crc = 0xA5AU;
    for (int bit = 19; bit >= 0; --bit) {
        const uint32_t feedback = ((crc >> 11) ^ (data >> bit)) & 1U;
        crc = (crc << 1) & 0xFFFU;
        if (feedback) crc ^= 0x80FU;
    }
    return data | (crc << 20);
}

bool unpackWarmState(uint32_t word, WarmState& state)
{
    if (word == 0U || packWarmState(WarmState{static_cast<uint16_t>(word & 0x3FFU),
            static_cast<uint8_t>((word >> 10) & 7U), static_cast<uint8_t>((word >> 13) & 0x7FU)}) != word)
        return false;
    const uint16_t parent = static_cast<uint16_t>(word & 0x3FFU);
    const uint8_t rank = static_cast<uint8_t>((word >> 10) & 7U);
    if ((parent == 0U) != (rank == 7U) || parent == kBroadcastAddress) return false;
    state.parent = parent;
    state.parentRank = parent ? rank : kNoRank;
    state.counterLow = static_cast<uint8_t>((word >> 13) & 0x7FU);
    return true;
}

void Engine::begin(uint32_t nowMs) { start(nowMs, nullptr); }

void Engine::begin(uint32_t nowMs, const WarmState& warm) { start(nowMs, &warm); }

WarmState Engine::warmState() const
{
    WarmState state;
    if (config_.role == Role::Leaf && parent_ >= 0) {
        state.parent = neighbours_[parent_].address;
        state.parentRank = neighbours_[parent_].rank;
    }
    state.counterLow = static_cast<uint8_t>(counter_[0] & 0x7FU);
    return state;
}

void Engine::start(uint32_t nowMs, const WarmState* warm)
{
    if (config_.role != Role::Leaf) warm = nullptr; // routers and gateways never sleep
    for (auto& n : neighbours_) n = Neighbour();
    for (auto& r : routes_) r = ReverseRoute();
    for (auto& d : duplicates_) d = DuplicateEntry();
    for (auto& a : acks_) a = PendingAck();
    for (auto& e : queue_) e.state = EntryState::Free;
    for (auto& r : assemblies_) r.used = false;
    duplicateNext_ = 0;
    parent_ = -1;
    rank_ = config_.role == Role::Gateway ? 0U : kNoRank;
    stats_ = Stats();
    // Reboot-safe counters (flow scenario 9 fix): continue from the last
    // persisted reservation, and persist the next block before any value of it
    // goes on air, so a reset never reuses a sequence number.
    for (uint8_t space = 0; space < 2U; ++space) {
        const uint32_t end = host_.loadCounterReservation(space);
        if (warm != nullptr && space == 0U && counterBlock(0) <= 127U && end >= counterBlock(0)) {
            // Waking from Standby: the counter is the one value in [end - block, end]
            // with the stored low bits. Nothing is written: the block is still ours.
            const uint32_t base = end - counterBlock(0);
            const uint32_t value = base + ((static_cast<uint32_t>(warm->counterLow) - base) & 0x7FU);
            if (value <= end) {
                counter_[0] = value;
                reservedEnd_[0] = end;
                continue;
            }
        }
        if (warm != nullptr && space == 1U) {
            counter_[1] = end;      // a leaf sends no beacons: reserve only if it ever does
            reservedEnd_[1] = end;
            continue;
        }
        // Cold start. The last value sent before the reset lies somewhere in the
        // block that ends at `end`, possibly just below it, so continuing at `end`
        // could look like a small gap. Skip one whole block instead: a reboot then
        // always jumps more than one block ahead (101..200 with the default data
        // block), which the server counts as a reboot, never as lost messages
        // (design 5.1, 5.8). A blank image (0) has no history and starts at 0.
        counter_[space] = end != 0U ? end + counterBlock(space) : 0U;
        reservedEnd_[space] = counter_[space] + counterBlock(space);
        (void)host_.saveCounterReservation(space, reservedEnd_[space]);
    }
    txBusyUntilMs_ = nowMs;
    ackGuardUntilMs_ = nowMs;
    receiveWindowUntilMs_ = nowMs;
    beaconArmed_ = false;
    withdrawalPending_ = false;
    holdDown_ = false;
    // Gateways start at a random point of the interval so a site-wide power
    // return does not make them beacon together (flow scenario 10 fix).
    if (config_.role == Role::Gateway) scheduleBeacon(nowMs, config_.beaconIntervalMs);
    started_ = true;
    if (warm != nullptr && warm->parent != 0U && warm->parent != config_.address &&
        warm->parentRank < kMaxHopCount) {
        // The parent of the last wake: trusted as if its beacon had just arrived.
        const int index = allocNeighbour(warm->parent, warm->parentRank);
        if (index >= 0) {
            Neighbour& n = neighbours_[index];
            n.rank = warm->parentRank;
            n.lastBeaconMs = nowMs;
            n.lastHeardMs = nowMs;
            n.history = 0x0FU;
            n.state = NeighbourState::Active;
            adoptParent(index, nowMs);
        }
    }
}

uint32_t Engine::airtimeMs(size_t frameLength) const
{
    return config_.airtimeBaseMs + static_cast<uint32_t>((frameLength * config_.airtimePerByteUs + 999U) / 1000U);
}

uint32_t Engine::randomBetween(uint32_t low, uint32_t high)
{
    if (high <= low) return low;
    return low + host_.random32() % (high - low + 1U);
}

uint32_t Engine::backoffMs(const QueueEntry& e)
{
    // Binary exponential backoff over the message's transmissions: senders that
    // keep colliding spread out instead of colliding again (flow scenario 10).
    const uint8_t doublings = e.transmissions > 4U ? 4U : (e.transmissions > 0U ? e.transmissions - 1U : 0U);
    return randomBetween(config_.retryBackoffMinMs << doublings, config_.retryBackoffMaxMs << doublings);
}

uint16_t Engine::nextSequence(uint8_t space)
{
    if (counter_[space] >= reservedEnd_[space]) {
        reservedEnd_[space] = counter_[space] + counterBlock(space);
        (void)host_.saveCounterReservation(space, reservedEnd_[space]);
    }
    return static_cast<uint16_t>(counter_[space]++);
}

void Engine::emit(EventKind kind, const FrameHeader* h, const uint8_t* payload, uint16_t peer,
                  uint8_t value, DropReason reason)
{
    Event ev;
    ev.kind = kind;
    ev.type = h != nullptr ? h->type : MessageType::Beacon;
    ev.origin = h != nullptr ? h->origin : config_.address;
    ev.finalDestination = h != nullptr ? h->finalDestination : kBroadcastAddress;
    ev.sequence = h != nullptr ? h->sequence : 0U;
    ev.fragment = h != nullptr ? fragmentOf(*h, payload) : 0xFFU;
    ev.peer = peer;
    ev.value = value;
    ev.reason = reason;
    host_.event(ev);
}

// ------------------------------------------------------------------ queries

uint16_t Engine::parentAddress() const
{
    return parent_ >= 0 ? neighbours_[parent_].address : 0U;
}

uint16_t Engine::gatewayId() const
{
    if (config_.role == Role::Gateway) return config_.address;
    return parent_ >= 0 ? neighbours_[parent_].gateway : 0U;
}

size_t Engine::queueDepth() const
{
    size_t depth = 0;
    for (const auto& e : queue_) depth += e.state != EntryState::Free ? 1U : 0U;
    return depth;
}

bool Engine::hasPendingAck() const
{
    for (const auto& a : acks_)
        if (a.used) return true;
    return false;
}

uint32_t Engine::counterBlock(uint8_t space) const
{
    const uint32_t block = space == 0U ? config_.dataCounterBlock : config_.beaconCounterBlock;
    return block != 0U ? block : kCounterBlock;
}

size_t Engine::freeEntries() const { return ROUTING_QUEUE_CAPACITY - queueDepth(); }

size_t Engine::neighbourCount() const
{
    size_t count = 0;
    for (const auto& n : neighbours_) count += n.used ? 1U : 0U;
    return count;
}

size_t Engine::childCount(uint32_t nowMs) const
{
    size_t count = 0;
    for (const auto& r : routes_)
        count += (r.used && r.direct && !due(nowMs, r.expiresMs)) ? 1U : 0U;
    return count;
}

bool Engine::wantsReceiver(uint32_t nowMs) const
{
    if (config_.role != Role::Leaf || !config_.sleepy) return true;
    if (queueDepth() != 0U || !due(nowMs, receiveWindowUntilMs_)) return true;
    for (const auto& a : acks_)
        if (a.used) return true;
    return false;
}

void Engine::notePeak()
{
    const size_t depth = queueDepth();
    if (depth > stats_.queuePeak) stats_.queuePeak = static_cast<uint8_t>(depth);
}

// -------------------------------------------------------------- neighbours

int Engine::findNeighbour(uint16_t address) const
{
    for (size_t i = 0; i < ROUTING_MAX_NEIGHBOURS; ++i)
        if (neighbours_[i].used && neighbours_[i].address == address) return static_cast<int>(i);
    return -1;
}

int Engine::allocNeighbour(uint16_t address, uint8_t rank)
{
    int victim = -1;
    for (size_t i = 0; i < ROUTING_MAX_NEIGHBOURS; ++i)
        if (!neighbours_[i].used) { victim = static_cast<int>(i); break; }
    if (victim < 0) {
        // Full: forget the stalest inactive entry, else the worst-ranked one
        // that is worse than the newcomer. The current parent is never evicted.
        uint32_t oldest = 0;
        for (size_t i = 0; i < ROUTING_MAX_NEIGHBOURS; ++i) {
            const Neighbour& n = neighbours_[i];
            if (static_cast<int>(i) == parent_ || n.state != NeighbourState::Inactive) continue;
            const uint32_t age = 0U - n.lastBeaconMs; // larger = older, wrap tolerant enough here
            if (victim < 0 || age > oldest) { victim = static_cast<int>(i); oldest = age; }
        }
        if (victim < 0) {
            for (size_t i = 0; i < ROUTING_MAX_NEIGHBOURS; ++i) {
                const Neighbour& n = neighbours_[i];
                if (static_cast<int>(i) == parent_ || n.rank <= rank) continue;
                if (victim < 0 || n.rank > neighbours_[victim].rank) victim = static_cast<int>(i);
            }
        }
        if (victim < 0) return -1;
    }
    Neighbour& n = neighbours_[victim];
    n = Neighbour();
    n.used = true;
    n.address = address;
    return victim;
}

bool Engine::eligibleParent(const Neighbour& n, bool ignoreRankRule) const
{
    if (!n.used || n.state != NeighbourState::Active || n.rank >= kMaxHopCount) return false;
    if (n.rank != 0U && n.parent == config_.address) return false; // parent-ID check (flow scenario 6)
    if (!ignoreRankRule && parent_ >= 0 && &n != &neighbours_[parent_] && n.rank >= rank_)
        return false; // DDS: a router refuses a parent ranked above itself
    // After losing its parent a node may still move up at once: a neighbour
    // ranked better than its old rank cannot be one of its descendants (local
    // repair, no withdrawal). A neighbour ranked equal or worse may route
    // through this node, so only a beacon heard after the loss is trusted
    // (no count to infinity).
    if (parent_ < 0 && holdDown_ && n.rank >= rankBeforeLoss_ &&
        static_cast<int32_t>(n.lastBeaconMs - parentLostAtMs_) <= 0)
        return false;
    return true;
}

void Engine::adoptParent(int index, uint32_t now)
{
    parent_ = index;
    rank_ = static_cast<uint8_t>(neighbours_[index].rank + 1U);
    ++stats_.parentChanges;
    withdrawalPending_ = false;
    holdDown_ = false;
    emit(EventKind::ParentChanged, nullptr, nullptr, neighbours_[index].address, rank_);
    if (config_.role == Role::Router && !beaconArmed_) scheduleBeacon(now, config_.routerFirstBeaconMaxMs);
    const uint8_t freshBudget = config_.maxTransmissionsPerMessage > 4U
        ? static_cast<uint8_t>(config_.maxTransmissionsPerMessage - 4U) : 0U;
    for (auto& e : queue_) {
        if (e.state == EntryState::Free || e.downlink) continue;
        // Attempts spent on a dead parent must not starve the new route: every
        // waiting message gets at least two transactions through the new parent.
        if (e.transmissions > freshBudget) e.transmissions = freshBudget;
        if (e.state == EntryState::WaitRoute) e.readyAtMs = now; // drain the buffer through the new parent
    }
}

void Engine::selectParent(uint32_t now)
{
    if (config_.role == Role::Gateway) return;
    if (parent_ >= 0 && !eligibleParent(neighbours_[parent_], true)) {
        const uint16_t lost = neighbours_[parent_].address;
        rankBeforeLoss_ = rank_;
        parent_ = -1;
        rank_ = kNoRank;
        holdDown_ = true;
        parentLostAtMs_ = now;
        ++stats_.parentLost;
        emit(EventKind::ParentLost, nullptr, nullptr, lost);
        // A router without a route withdraws at once, so its children re-select
        // without waiting for K missed beacons (cancelled below if it repairs
        // locally through a better-ranked neighbour).
        if (config_.role == Role::Router && beaconArmed_) {
            beaconArmed_ = false;
            withdrawalPending_ = true;
        }
    }
    int best = -1;
    for (size_t i = 0; i < ROUTING_MAX_NEIGHBOURS; ++i) {
        const Neighbour& n = neighbours_[i];
        if (!eligibleParent(n, parent_ < 0)) continue;
        if (best < 0) { best = static_cast<int>(i); continue; }
        const Neighbour& b = neighbours_[best];
        if (n.rank != b.rank) { if (n.rank < b.rank) best = static_cast<int>(i); continue; }
        if (best == parent_) continue;                 // keep the current parent on ties
        if (n.accepting != b.accepting) { if (n.accepting) best = static_cast<int>(i); continue; }
        if (static_cast<int>(i) == parent_ || n.address < b.address) best = static_cast<int>(i);
    }
    if (parent_ < 0) {
        if (best >= 0) {
            const bool localRepair = withdrawalPending_;
            adoptParent(best, now);
            // Still advertising: keep the beacon schedule instead of restarting it.
            if (localRepair && config_.role == Role::Router) beaconArmed_ = true;
        }
        return;
    }
    // Switch only to a strictly better neighbour heard on two consecutive beacons.
    if (best >= 0 && best != parent_ && neighbours_[best].rank < neighbours_[parent_].rank &&
        (neighbours_[best].history & 0x03U) == 0x03U) {
        ++stats_.parentSwitches;
        adoptParent(best, now);
        return;
    }
    rank_ = static_cast<uint8_t>(neighbours_[parent_].rank + 1U);
}

void Engine::neighbourSucceeded(uint16_t address)
{
    const int i = findNeighbour(address);
    if (i >= 0) neighbours_[i].failures = 0;
}

void Engine::neighbourFailed(uint16_t address, uint32_t now)
{
    ++stats_.transactionFailures;
    const int i = findNeighbour(address);
    if (i < 0) return;
    Neighbour& n = neighbours_[i];
    ++n.failures;
    // With no other usable neighbour, declaring this one dead would only stop
    // all traffic; a dead neighbour is still detected by its missed beacons.
    size_t alternatives = 0;
    for (const auto& other : neighbours_)
        alternatives += (&other != &n && eligibleParent(other, true)) ? 1U : 0U;
    if (alternatives == 0U) return;
    if (n.failures >= config_.failedTransactionsInactive && n.state == NeighbourState::Active && i == parent_) {
        // Only a better-ranked neighbour replaces the parent without a withdrawal
        // (local repair). Without one, dropping a parent that is still heard would
        // orphan this node and its whole subtree for the ~4.5 min a recovery takes,
        // although its hops failed only in a collision burst (phase 3, scenario 11).
        bool betterRanked = false;
        for (const auto& other : neighbours_)
            betterRanked = betterRanked || (&other != &n && eligibleParent(other, true) && other.rank < rank_);
        if (!betterRanked && static_cast<int32_t>(now - n.lastHeardMs) < static_cast<int32_t>(config_.parentSilenceMs)) {
            ++stats_.inactivationsDeferred;
            return;
        }
    }
    if (n.failures >= config_.failedTransactionsInactive && n.state == NeighbourState::Active) {
        // Recovery then needs 3 of the next 4 beacons (flow scenario 4 fix).
        n.state = NeighbourState::Inactive;
        n.history = 0;
        ++stats_.inactiveByFailures;
        emit(EventKind::NeighbourInactive, nullptr, nullptr, address, n.failures);
        selectParent(now);
    }
}

void Engine::ageNeighbours(uint32_t now)
{
    const uint32_t interval = config_.beaconIntervalMs * (100U + config_.beaconJitterPercent) / 100U;
    bool changed = false;
    for (size_t i = 0; i < ROUTING_MAX_NEIGHBOURS; ++i) {
        Neighbour& n = neighbours_[i];
        if (!n.used) continue;
        // Active: silent for K intervals. Inactive: beacon history only (3 of 4).
        const uint32_t since = n.state == NeighbourState::Active &&
                               static_cast<int32_t>(n.lastHeardMs - n.lastBeaconMs) > 0 ? n.lastHeardMs : n.lastBeaconMs;
        const uint32_t elapsed = now - since;
        const uint32_t missed = interval != 0U ? elapsed / interval : 0U;
        while (n.missedCounted < missed && n.missedCounted < 32U) {
            n.history = static_cast<uint8_t>((n.history << 1) & 0x0FU);
            ++n.missedCounted;
        }
        if (missed >= config_.missedBeaconsInactive && n.state == NeighbourState::Active) {
            n.state = NeighbourState::Inactive;
            ++stats_.inactiveBySilence;
            emit(EventKind::NeighbourInactive, nullptr, nullptr, n.address, static_cast<uint8_t>(missed));
            changed = true;
        }
        if (missed >= 4U * config_.missedBeaconsInactive && static_cast<int>(i) != parent_) n.used = false;
    }
    if (changed) selectParent(now);
}

void Engine::handleBeacon(const FrameHeader& h, const uint8_t* p, uint32_t now)
{
    if (h.destination != kBroadcastAddress || h.origin != h.source || h.payloadLength < 6U) return;
    const uint16_t gateway = getU16(p);
    const uint8_t rank = p[2];
    const uint16_t parent = getU16(p + 3);
    int index = findNeighbour(h.source);
    if (index >= 0) {
        // DDS: a beacon whose sequence did not increase is discarded and does
        // not refresh liveness. A rebooted sender jumps ahead (counter blocks).
        if (!sequenceNewer(h.sequence, neighbours_[index].lastSequence)) {
            ++stats_.beaconsDiscarded;
            emit(EventKind::BeaconDiscarded, &h, p, h.source);
            return;
        }
    } else {
        index = allocNeighbour(h.source, rank);
        if (index < 0) return;
    }
    Neighbour& n = neighbours_[index];
    n.gateway = gateway;
    n.rank = rank;
    n.parent = parent;
    n.accepting = (p[5] & kBeaconFlagAccepting) != 0U || rank == 0U;
    n.lastSequence = h.sequence;
    n.lastBeaconMs = now;
    n.lastHeardMs = now;
    n.history = static_cast<uint8_t>(((n.history << 1) | 1U) & 0x0FU);
    n.missedCounted = 0;
    // A fresh beacon proves the link works: failures under congestion are
    // not counted against a neighbour that keeps being heard. A noisy link
    // loses its beacons too and still becomes inactive (flow scenario 4).
    if (n.state == NeighbourState::Active) n.failures = 0;
    if (n.state == NeighbourState::Inactive && bits4(n.history) >= config_.recoveryBeacons) {
        n.state = NeighbourState::Active;
        n.failures = 0;
        emit(EventKind::NeighbourActive, nullptr, nullptr, n.address, rank);
    }
    if (parent == config_.address && rank != kNoRank) learnDirectRoute(h.source, now);
    selectParent(now);
}

// ----------------------------------------------------------------- routes

int Engine::findRoute(uint16_t origin) const
{
    for (size_t i = 0; i < ROUTING_REVERSE_ROUTES; ++i)
        if (routes_[i].used && routes_[i].origin == origin) return static_cast<int>(i);
    return -1;
}

int Engine::allocRoute(uint16_t origin, uint32_t now)
{
    int slot = findRoute(origin);
    if (slot >= 0) return slot;
    uint32_t soonest = 0;
    for (size_t i = 0; i < ROUTING_REVERSE_ROUTES; ++i) {
        const ReverseRoute& r = routes_[i];
        if (!r.used || due(now, r.expiresMs)) { slot = static_cast<int>(i); break; }
        const uint32_t left = r.expiresMs - now;
        if (slot < 0 || left < soonest) { slot = static_cast<int>(i); soonest = left; }
    }
    routes_[slot] = ReverseRoute();
    routes_[slot].origin = origin;
    return slot;
}

void Engine::learnRoute(const FrameHeader& h, uint32_t now)
{
    if (!isUplinkType(h.type) || h.origin == config_.address || h.origin == kSinkAddress) return;
    const int existing = findRoute(h.origin);
    if (existing >= 0) {
        const ReverseRoute& r = routes_[existing];
        // An old buffered frame must not move a fresh route (design 5.5).
        if (r.sequenceKnown && !due(now, r.expiresMs) && h.sequence != r.lastSequence &&
            !sequenceNewer(h.sequence, r.lastSequence))
            return;
    }
    const int slot = allocRoute(h.origin, now);
    ReverseRoute& r = routes_[slot];
    const bool changed = !r.used || r.nextHop != h.source;
    r.used = true;
    r.nextHop = h.source;
    r.lastSequence = h.sequence;
    r.sequenceKnown = true;
    r.expiresMs = now + config_.reverseRouteLifetimeMs;
    r.direct = h.source == h.origin;
    r.sleepy = r.direct && h.sleepyOrigin;
    if (changed) emit(EventKind::RouteLearned, &h, nullptr, h.source);
}

void Engine::learnDirectRoute(uint16_t child, uint32_t now)
{
    const int slot = allocRoute(child, now);
    ReverseRoute& r = routes_[slot];
    r.used = true;
    r.nextHop = child;
    r.direct = true;
    r.sleepy = false; // routers never sleep
    r.expiresMs = now + config_.reverseRouteLifetimeMs;
}

// ------------------------------------------------------------- duplicates

bool Engine::isDuplicate(const FrameHeader& h, const uint8_t* payload, uint32_t now) const
{
    const uint8_t fragment = fragmentOf(h, payload);
    const uint8_t kind = kindOf(h.type);
    for (const auto& d : duplicates_)
        if (d.used && !due(now, d.expiresMs) && d.origin == h.origin && d.sequence == h.sequence &&
            d.fragment == fragment && d.kind == kind)
            return true;
    return false;
}

void Engine::recordDuplicate(const FrameHeader& h, const uint8_t* payload, uint32_t now)
{
    DuplicateEntry& d = duplicates_[duplicateNext_];
    duplicateNext_ = (duplicateNext_ + 1U) % ROUTING_DUPLICATE_ENTRIES;
    d.used = true;
    d.origin = h.origin;
    d.sequence = h.sequence;
    d.fragment = fragmentOf(h, payload);
    d.kind = kindOf(h.type);
    d.expiresMs = now + config_.duplicateLifetimeMs;
}

// -------------------------------------------------------------------- ACKs

void Engine::queueAck(const FrameHeader& h, const uint8_t* payload, AckStatus status)
{
    const uint8_t fragment = fragmentOf(h, payload);
    PendingAck* slot = nullptr;
    for (auto& a : acks_) {
        if (a.used && a.peer == h.source && a.origin == h.origin && a.sequence == h.sequence && a.fragment == fragment) {
            slot = &a;
            break;
        }
        if (!a.used && slot == nullptr) slot = &a;
    }
    if (slot == nullptr) return; // the sender retries
    slot->used = true;
    slot->peer = h.source;
    slot->origin = h.origin;
    slot->sequence = h.sequence;
    slot->fragment = fragment;
    slot->status = status;
}

bool Engine::transmitAck(uint32_t now)
{
    for (auto& a : acks_) {
        if (!a.used) continue;
        FrameHeader h;
        h.type = MessageType::Ack;
        h.network = config_.network;
        h.source = config_.address;
        h.destination = a.peer;
        h.origin = a.origin;
        h.finalDestination = a.peer;
        h.sequence = a.sequence;
        h.hopCount = 0;
        uint8_t body[2] = {static_cast<uint8_t>(a.status), a.fragment};
        h.payloadLength = a.fragment != 0xFFU ? 2U : 1U;
        uint8_t frame[kMaxFrameLength];
        const size_t length = encodeFrame(h, body, frame, sizeof(frame));
        a.used = false;
        if (length == 0U || !host_.radioTransmit(frame, length)) return false;
        txBusyUntilMs_ = now + airtimeMs(length);
        ++stats_.acksSent;
        ++stats_.framesSent;
        Event ev{};
        ev.kind = EventKind::AckSent;
        ev.type = MessageType::Ack;
        ev.origin = a.origin;
        ev.finalDestination = kBroadcastAddress; // not kept for an owed ACK
        ev.sequence = a.sequence;
        ev.fragment = a.fragment;
        ev.peer = a.peer;
        ev.value = static_cast<uint8_t>(a.status);
        ev.reason = DropReason::None;
        host_.event(ev);
        return true;
    }
    return false;
}

void Engine::handleAck(const FrameHeader& h, const uint8_t* p, uint32_t now)
{
    if (h.payloadLength < 1U) return;
    const AckStatus status = static_cast<AckStatus>(p[0]);
    const uint8_t fragment = h.payloadLength >= 2U ? p[1] : 0xFFU;
    for (auto& e : queue_) {
        if (e.state != EntryState::AwaitAck || e.broadcast || e.nextHop != h.source ||
            e.header.origin != h.origin || e.header.sequence != h.sequence ||
            fragmentOf(e.header, e.payload) != fragment)
            continue;
        ++stats_.acksReceived;
        ackGuardUntilMs_ = now; // the ACK we were listening for has arrived
        emit(EventKind::AckReceived, &e.header, e.payload, h.source, static_cast<uint8_t>(status));
        if (status == AckStatus::Accepted || status == AckStatus::Duplicate) {
            neighbourSucceeded(h.source);
            // A leaf whose parent just failed adopts the neighbour that carried its message:
            // it has no children, so no loop can form. A sleeping leaf keeps no failure count
            // across Standby and would otherwise retry a dead parent on every wake.
            if (config_.role == Role::Leaf && e.own && parent_ >= 0 &&
                neighbours_[parent_].address != h.source && neighbours_[parent_].failures > 0U) {
                const int carrier = findNeighbour(h.source);
                if (carrier >= 0 && eligibleParent(neighbours_[carrier], true)) {
                    ++stats_.parentSwitches;
                    adoptParent(carrier, now);
                }
            }
            if (e.own && !e.downlink && config_.sleepy) receiveWindowUntilMs_ = now + config_.receiveWindowMs;
            if (!e.own) ++stats_.forwarded;
            freeEntry(e);
            return;
        }
        if (status == AckStatus::QueueFull && e.downlink) {
            e.state = EntryState::Ready; // busy, not broken: same hop again later
            e.attempts = 0;
            e.readyAtMs = now + randomBetween(config_.retryBackoffMinMs, config_.retryBackoffMaxMs);
            return;
        }
        markTried(e, h.source);
        e.hopAssigned = false;
        if (e.downlink) {
            startFlood(e, now);
            return;
        }
        if (pickUplinkHop(e, now)) {
            ++stats_.alternates;
            e.state = EntryState::Ready;
            // A busy or route-less neighbour: back off at random before the next one.
            e.readyAtMs = now + backoffMs(e);
            emit(EventKind::Alternate, &e.header, e.payload, e.nextHop);
        } else {
            handleNoHop(e, now);
        }
        return;
    }
}

// ------------------------------------------------------------- receive path

void Engine::onFrame(const uint8_t* frame, size_t length, uint32_t nowMs)
{
    if (!started_) return;
    FrameHeader h;
    const uint8_t* payload = nullptr;
    size_t consumed = 0;
    if (decodeFrame(frame, length, h, payload, consumed) != DecodeStatus::Ok || consumed != length) {
        ++stats_.badFrames;
        return;
    }
    if (h.network != config_.network || h.source == config_.address) return;
    ++stats_.framesReceived;
    emit(EventKind::FrameReceived, &h, payload, h.source);
    // Anything heard from a neighbour proves it is alive; a beacon lost in a
    // busy channel then does not make an active router look dead.
    const int heard = findNeighbour(h.source);
    if (heard >= 0) {
        neighbours_[heard].lastHeardMs = nowMs;
        if (neighbours_[heard].state == NeighbourState::Active) neighbours_[heard].missedCounted = 0;
    }
    switch (h.type) {
    case MessageType::Beacon:
        handleBeacon(h, payload, nowMs);
        break;
    case MessageType::Ack:
        if (h.destination == config_.address) handleAck(h, payload, nowMs);
        break;
    case MessageType::Data:
    case MessageType::Status:
    case MessageType::CommandResult:
    case MessageType::Command:
        if (h.flood && h.destination == kBroadcastAddress) handleFlood(h, payload, nowMs);
        else if (h.destination == config_.address) handleUnicast(h, payload, nowMs);
        break;
    default:
        break;
    }
}

bool Engine::reassemblyRoom(const FrameHeader& h) const
{
    for (const auto& r : assemblies_)
        if (!r.used || (r.origin == h.origin && r.sequence == h.sequence)) return true;
    return false;
}

uint32_t Engine::commandLifetimeMs(const FrameHeader& h, const uint8_t* payload) const
{
    if (h.type != MessageType::Command || h.payloadLength < kCommandLifetimeLength) return 0U;
    return static_cast<uint32_t>(getU16(payload)) * 1000U;
}

void Engine::handleUnicast(const FrameHeader& h, const uint8_t* p, uint32_t now)
{
    const bool uplink = isUplinkType(h.type);
    const bool command = h.type == MessageType::Command;
    if (h.origin == config_.address) {
        queueAck(h, p, AckStatus::Duplicate); // our own message came back: stop it here
        emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::Loop);
        return;
    }
    if (isDuplicate(h, p, now)) {
        // DDS: a node that gets a packet twice drops it but ACKs again.
        ++stats_.duplicates;
        emit(EventKind::Duplicate, &h, p, h.source);
        queueAck(h, p, AckStatus::Duplicate);
        if (uplink) releaseMailbox(h.source, now);
        return;
    }
    const bool final = uplink ? config_.role == Role::Gateway : h.finalDestination == config_.address;
    if (final) {
        if (uplink && !host_.canAcceptUplink(h.type, h.origin)) {
            ++stats_.dropQueueFull;
            emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::HostRefused);
            queueAck(h, p, AckStatus::QueueFull);
            return;
        }
        if (h.fragmented && !reassemblyRoom(h)) {
            ++stats_.dropQueueFull;
            emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::Reassembly);
            queueAck(h, p, AckStatus::QueueFull);
            return;
        }
        recordDuplicate(h, p, now);
        if (uplink) learnRoute(h, now);
        queueAck(h, p, AckStatus::Accepted);
        deliverOrAssemble(h, p, now);
        if (uplink) releaseMailbox(h.source, now);
        return;
    }
    if (config_.role == Role::Leaf) { // leaves never forward
        emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::NoRoute);
        queueAck(h, p, AckStatus::NoRoute);
        return;
    }
    if (h.hopCount == 0U) {
        ++stats_.dropHopLimit;
        emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::HopLimit);
        queueAck(h, p, AckStatus::NoRoute);
        return;
    }
    if (command && commandLifetimeMs(h, p) == 0U) {
        ++stats_.dropExpired;
        emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::Expired);
        queueAck(h, p, AckStatus::Accepted);
        return;
    }
    const int slot = allocEntry();
    if (slot < 0) {
        // Reserve before ACK: never claim success without a place to store it.
        ++stats_.dropQueueFull;
        emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::QueueFull);
        queueAck(h, p, AckStatus::QueueFull);
        return;
    }
    QueueEntry& e = queue_[slot];
    recordDuplicate(h, p, now);
    if (uplink) learnRoute(h, now);
    e.header = h;
    e.header.hopCount = static_cast<uint8_t>(h.hopCount - 1U);
    e.header.flood = false;
    memcpy(e.payload, p, h.payloadLength);
    e.own = false;
    e.downlink = command;
    e.broadcast = false;
    e.floodTried = false;
    e.priority = (command || h.type == MessageType::CommandResult) ? 1U : 2U;
    e.expiresMs = now + (command ? commandLifetimeMs(h, p) : config_.messageLifetimeMs);
    e.readyAtMs = now + randomBetween(config_.forwardJitterMinMs, config_.forwardJitterMaxMs);
    e.attempts = 0;
    e.transmissions = 0;
    e.round = 0;
    e.triedCount = 0;
    e.hopAssigned = false;
    e.state = EntryState::Ready;
    if (command) routeDownlink(e, now);
    notePeak();
    queueAck(h, p, AckStatus::Accepted);
    if (uplink) releaseMailbox(h.source, now);
}

void Engine::handleFlood(const FrameHeader& h, const uint8_t* p, uint32_t now)
{
    if (h.type != MessageType::Command || h.origin == config_.address) return;
    if (isDuplicate(h, p, now)) {
        ++stats_.duplicates; // flood copies are never ACKed
        return;
    }
    recordDuplicate(h, p, now);
    const uint16_t target = h.finalDestination;
    if (target == config_.address || target == kBroadcastAddress) deliverOrAssemble(h, p, now);
    if (config_.role != Role::Router || target == config_.address || h.hopCount == 0U) return;
    const uint32_t lifetime = commandLifetimeMs(h, p);
    if (lifetime == 0U) return;
    const int slot = allocEntry();
    if (slot < 0) {
        ++stats_.dropQueueFull;
        emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::QueueFull);
        return;
    }
    QueueEntry& e = queue_[slot];
    e.header = h;
    e.header.hopCount = static_cast<uint8_t>(h.hopCount - 1U);
    memcpy(e.payload, p, h.payloadLength);
    e.own = false;
    e.downlink = true;
    e.priority = 1U;
    e.expiresMs = now + lifetime;
    e.attempts = 0;
    e.transmissions = 0;
    e.round = 0;
    e.triedCount = 0;
    e.hopAssigned = false;
    e.state = EntryState::Ready;
    e.readyAtMs = now + randomBetween(config_.forwardJitterMinMs, config_.forwardJitterMaxMs);
    // A router that knows the target turns the last leg into a unicast.
    const int route = target != kBroadcastAddress ? findRoute(target) : -1;
    const int neighbour = target != kBroadcastAddress ? findNeighbour(target) : -1;
    const bool known = (route >= 0 && !due(now, routes_[route].expiresMs)) ||
                       (neighbour >= 0 && neighbours_[neighbour].state == NeighbourState::Active);
    if (known) {
        e.header.flood = false;
        e.broadcast = false;
        e.floodTried = true; // a failed unicast leg does not start a second flood
        routeDownlink(e, now);
    } else {
        startFlood(e, now);
    }
    notePeak();
}

void Engine::deliverOrAssemble(const FrameHeader& h, const uint8_t* p, uint32_t now)
{
    if (!h.fragmented) {
        deliverMessage(h, h.source, p, h.payloadLength, now);
        return;
    }
    const uint8_t index = p[0];
    const uint8_t count = p[1];
    const size_t size = h.payloadLength - kFragmentHeaderLength;
    Reassembly* slot = nullptr;
    for (auto& r : assemblies_)
        if (r.used && r.origin == h.origin && r.sequence == h.sequence) { slot = &r; break; }
    if (slot == nullptr) {
        for (auto& r : assemblies_)
            if (!r.used) { slot = &r; break; }
        if (slot == nullptr) return;
        slot->used = true;
        slot->origin = h.origin;
        slot->sequence = h.sequence;
        slot->header = h;
        slot->previousHop = h.source;
        slot->count = count;
        slot->receivedMask = 0;
        slot->lastSize = 0;
        slot->expiresMs = now + config_.reassemblyTimeoutMs;
    }
    if (count != slot->count || (index + 1U < count && size != kMaxFragmentData) ||
        static_cast<size_t>(index) * kMaxFragmentData + size > kMaxMessageLength) {
        emit(EventKind::Dropped, &h, p, h.source, 0, DropReason::Reassembly);
        slot->used = false;
        return;
    }
    memcpy(slot->data + static_cast<size_t>(index) * kMaxFragmentData, p + kFragmentHeaderLength, size);
    if (index + 1U == count) slot->lastSize = static_cast<uint16_t>(size);
    slot->receivedMask = static_cast<uint8_t>(slot->receivedMask | (1U << index));
    if (slot->receivedMask == static_cast<uint8_t>((1U << count) - 1U)) {
        const size_t total = static_cast<size_t>(count - 1U) * kMaxFragmentData + slot->lastSize;
        slot->used = false;
        FrameHeader whole = slot->header;
        whole.fragmented = false;
        deliverMessage(whole, slot->previousHop, slot->data, total, now);
    }
}

void Engine::deliverMessage(const FrameHeader& h, uint16_t previousHop, const uint8_t* data,
                            size_t length, uint32_t now)
{
    Delivery d;
    d.type = h.type;
    d.origin = h.origin;
    d.sequence = h.sequence;
    d.previousHop = previousHop;
    d.finalDestination = h.finalDestination;
    d.hopCount = h.hopCount;
    d.sleepyOrigin = h.sleepyOrigin;
    d.flood = h.flood;
    d.lifetimeRemainingMs = 0;
    if (h.type == MessageType::Command) {
        if (length < kCommandLifetimeLength) return;
        d.lifetimeRemainingMs = static_cast<uint32_t>(getU16(data)) * 1000U;
        if (d.lifetimeRemainingMs == 0U) {
            ++stats_.dropExpired;
            emit(EventKind::Dropped, &h, nullptr, previousHop, 0, DropReason::Expired);
            return;
        }
        data += kCommandLifetimeLength;
        length -= kCommandLifetimeLength;
    }
    d.payload = data;
    d.length = length;
    ++stats_.delivered;
    if (h.type == MessageType::Command && h.finalDestination == kBroadcastAddress) {
        broadcastCommandSeen_ = true;
        lastBroadcastCommandMs_ = now;
    }
    emit(EventKind::Delivered, &h, nullptr, previousHop, h.hopCount);
    host_.deliver(d);
}

// ------------------------------------------------------------------ queue

int Engine::allocEntry()
{
    for (size_t i = 0; i < ROUTING_QUEUE_CAPACITY; ++i)
        if (queue_[i].state == EntryState::Free) return static_cast<int>(i);
    return -1;
}

void Engine::freeEntry(QueueEntry& e) { e.state = EntryState::Free; }

bool Engine::triedAlready(const QueueEntry& e, uint16_t address) const
{
    for (uint8_t i = 0; i < e.triedCount; ++i)
        if (e.tried[i] == address) return true;
    return false;
}

void Engine::markTried(QueueEntry& e, uint16_t address)
{
    if (triedAlready(e, address)) return;
    if (e.triedCount < 4U) {
        e.tried[e.triedCount++] = address;
    } else {
        memmove(e.tried, e.tried + 1, 3U * sizeof(e.tried[0]));
        e.tried[3] = address;
    }
}

bool Engine::sendUplink(MessageType type, const uint8_t* payload, size_t length, uint32_t nowMs)
{
    if (!started_ || config_.role == Role::Gateway || !isUplinkType(type) || length == 0U ||
        length > kMaxMessageLength || payload == nullptr)
        return false;
    const uint8_t fragments = length <= kMaxPayloadLength
        ? 1U
        : static_cast<uint8_t>((length + kMaxFragmentData - 1U) / kMaxFragmentData);
    if (freeEntries() < fragments) {
        ++stats_.dropQueueFull;
        return false;
    }
    const uint16_t sequence = nextSequence(0);
    uint32_t jitter = config_.originJitterMaxMs;
    if (type == MessageType::CommandResult && broadcastCommandSeen_ && !due(nowMs, lastBroadcastCommandMs_ + 10000U))
        jitter += config_.broadcastReplySpreadMs; // answering a broadcast: spread the burst of replies
    const uint32_t start = nowMs + randomBetween(0, jitter);
    size_t offset = 0;
    for (uint8_t index = 0; index < fragments; ++index) {
        QueueEntry& e = queue_[allocEntry()];
        e.header = FrameHeader();
        e.header.type = type;
        e.header.network = config_.network;
        e.header.origin = config_.address;
        e.header.finalDestination = kSinkAddress;
        e.header.sequence = sequence;
        e.header.hopCount = config_.hopLimit;
        e.header.sleepyOrigin = config_.sleepy;
        e.header.securityVersion = config_.applicationSecurityVersion;
        e.header.securityFlags = config_.applicationSecurityFlags;
        if (fragments == 1U) {
            memcpy(e.payload, payload, length);
            e.header.payloadLength = static_cast<uint8_t>(length);
        } else {
            const size_t chunk = (length - offset) < kMaxFragmentData ? (length - offset) : kMaxFragmentData;
            e.header.fragmented = true;
            e.payload[0] = index;
            e.payload[1] = fragments;
            memcpy(e.payload + kFragmentHeaderLength, payload + offset, chunk);
            e.header.payloadLength = static_cast<uint8_t>(chunk + kFragmentHeaderLength);
            offset += chunk;
        }
        e.own = true;
        e.downlink = false;
        e.broadcast = false;
        e.floodTried = false;
        e.priority = type == MessageType::CommandResult ? 1U : 3U;
        e.expiresMs = nowMs + config_.messageLifetimeMs;
        e.readyAtMs = start + index; // fragments leave in order
        e.attempts = 0;
        e.transmissions = 0;
        e.round = 0;
        e.triedCount = 0;
        e.hopAssigned = false;
        e.state = EntryState::Ready;
    }
    notePeak();
    return true;
}

bool Engine::sendDownlink(uint16_t target, const uint8_t* payload, size_t length,
                          uint32_t lifetimeMs, uint32_t nowMs)
{
    if (!started_ || config_.role != Role::Gateway || !isAddress(target) || target == kSinkAddress ||
        length + kCommandLifetimeLength > kMaxPayloadLength || (length != 0U && payload == nullptr))
        return false;
    const int slot = allocEntry();
    if (slot < 0) {
        ++stats_.dropQueueFull;
        return false;
    }
    uint32_t seconds = (lifetimeMs + 999U) / 1000U;
    if (seconds == 0U) seconds = 1U;
    if (seconds > 0xFFFFU) seconds = 0xFFFFU;
    QueueEntry& e = queue_[slot];
    e.header = FrameHeader();
    e.header.type = MessageType::Command;
    e.header.network = config_.network;
    e.header.origin = config_.address;
    e.header.finalDestination = target;
    e.header.sequence = nextSequence(0);
    e.header.hopCount = config_.hopLimit;
    e.header.securityVersion = config_.applicationSecurityVersion;
    e.header.securityFlags = config_.applicationSecurityFlags;
    putU16(e.payload, static_cast<uint16_t>(seconds));
    if (length != 0U) memcpy(e.payload + kCommandLifetimeLength, payload, length);
    e.header.payloadLength = static_cast<uint8_t>(length + kCommandLifetimeLength);
    e.own = true;
    e.downlink = true;
    e.broadcast = false;
    e.floodTried = false;
    e.priority = 1U;
    e.expiresMs = nowMs + seconds * 1000U;
    e.readyAtMs = nowMs;
    e.attempts = 0;
    e.transmissions = 0;
    e.round = 0;
    e.triedCount = 0;
    e.hopAssigned = false;
    e.state = EntryState::Ready;
    routeDownlink(e, nowMs);
    notePeak();
    return true;
}

void Engine::routeDownlink(QueueEntry& e, uint32_t now)
{
    const uint16_t target = e.header.finalDestination;
    if (target == kBroadcastAddress) {
        startFlood(e, now);
        return;
    }
    uint16_t hop = 0;
    bool found = false;
    bool sleepy = false;
    const int r = findRoute(target);
    if (r >= 0 && !due(now, routes_[r].expiresMs) && !triedAlready(e, routes_[r].nextHop)) {
        hop = routes_[r].nextHop;
        sleepy = routes_[r].direct && routes_[r].sleepy;
        found = true;
    } else {
        const int n = findNeighbour(target);
        if (n >= 0 && neighbours_[n].state == NeighbourState::Active && !triedAlready(e, target)) {
            hop = target;
            found = true;
        }
    }
    if (!found) {
        // Stale or missing route: bounded flood (flow scenario 8 fix).
        if (!e.floodTried) startFlood(e, now);
        else handleNoHop(e, now);
        return;
    }
    e.nextHop = hop;
    e.hopAssigned = true;
    e.attempts = 0;
    if (sleepy && hop == target) {
        // The child's radio is off: hold the command until its next uplink.
        e.state = EntryState::Mailbox;
        ++stats_.mailboxHeld;
        emit(EventKind::MailboxHeld, &e.header, e.payload, target);
    } else {
        e.state = EntryState::Ready;
    }
}

void Engine::startFlood(QueueEntry& e, uint32_t now)
{
    if (config_.role == Role::Leaf || e.header.hopCount == 0U) {
        handleNoHop(e, now);
        return;
    }
    e.header.flood = true;
    e.broadcast = true;
    e.floodTried = true;
    e.hopAssigned = false;
    e.copiesLeft = config_.floodCopies > 0U ? static_cast<uint8_t>(config_.floodCopies - 1U) : 0U;
    e.state = EntryState::Ready;
    e.readyAtMs = now + randomBetween(0, config_.floodJitterMaxMs);
}

void Engine::releaseMailbox(uint16_t child, uint32_t now)
{
    for (auto& e : queue_) {
        if (e.state != EntryState::Mailbox || e.nextHop != child) continue;
        e.state = EntryState::Ready;
        e.priority = 0U;         // right after the ACK, inside the child's window
        e.readyAtMs = now;
        ++stats_.mailboxReleased;
        emit(EventKind::MailboxReleased, &e.header, e.payload, child);
    }
}

size_t Engine::eligibleUplinkHops() const
{
    size_t count = 0;
    for (const auto& n : neighbours_) count += eligibleParent(n, parent_ < 0) ? 1U : 0U;
    return count;
}

size_t Engine::trustedUplinkHops() const
{
    size_t count = 0;
    for (const auto& n : neighbours_)
        count += (eligibleParent(n, parent_ < 0) && n.failures < config_.failedTransactionsInactive) ? 1U : 0U;
    return count;
}

bool Engine::pickUplinkHop(QueueEntry& e, uint32_t)
{
    if (config_.role == Role::Gateway) return false;
    for (uint8_t round = 0; round < 2U; ++round) {
        if (parent_ >= 0 && !triedAlready(e, neighbours_[parent_].address) &&
            eligibleParent(neighbours_[parent_], true)) {
            e.nextHop = neighbours_[parent_].address;
            e.hopAssigned = true;
            e.attempts = 0;
            return true;
        }
        int best = -1;
        for (size_t i = 0; i < ROUTING_MAX_NEIGHBOURS; ++i) {
            const Neighbour& n = neighbours_[i];
            if (!eligibleParent(n, parent_ < 0) || triedAlready(e, n.address)) continue;
            if (best < 0 || n.rank < neighbours_[best].rank ||
                (n.rank == neighbours_[best].rank && n.address < neighbours_[best].address))
                best = static_cast<int>(i);
        }
        if (best >= 0) {
            e.nextHop = neighbours_[best].address;
            e.hopAssigned = true;
            e.attempts = 0;
            return true;
        }
        // Every candidate tried: start the next round of the "tries window".
        if (e.triedCount == 0U || e.round + 1U >= config_.candidateRounds) return false;
        ++e.round;
        e.triedCount = 0;
    }
    return false;
}

void Engine::handleNoHop(QueueEntry& e, uint32_t now)
{
    if (!e.downlink && (trustedUplinkHops() == 0U || e.transmissions < config_.maxTransmissionsPerMessage)) {
        // DDS: buffer while no parent is reachable and drain when a route
        // returns (lifetime-bounded, no transmissions used while orphaned).
        // A parent kept only because it is still heard (5.4) counts as no
        // route: its messages wait instead of spending their tries on it.
        // With neighbours that all failed, wait at random and retry within the
        // message's transmission budget ("tries window").
        e.state = EntryState::WaitRoute;
        e.hopAssigned = false;
        e.triedCount = 0;
        e.round = 0;
        const uint32_t base = trustedUplinkHops() == 0U ? config_.routeRetryMs / 3U : config_.routeRetryMs;
        e.readyAtMs = now + randomBetween(base / 2U, base + base / 2U); // random: no lock-step retries
        return;
    }
    ++stats_.dropNoRoute;
    emit(EventKind::Dropped, &e.header, e.payload, e.nextHop, 0, DropReason::NoRoute);
    freeEntry(e);
}

void Engine::expireEntries(uint32_t now)
{
    for (auto& e : queue_) {
        if (e.state == EntryState::Free || !due(now, e.expiresMs)) continue;
        ++stats_.dropExpired;
        emit(EventKind::Expired, &e.header, e.payload, e.nextHop, 0, DropReason::Expired);
        freeEntry(e);
    }
    for (auto& r : assemblies_)
        if (r.used && due(now, r.expiresMs)) {
            r.used = false;
            emit(EventKind::Dropped, &r.header, nullptr, r.previousHop, 0, DropReason::Reassembly);
        }
}

void Engine::handleAckTimeouts(uint32_t now)
{
    for (auto& e : queue_) {
        if (e.state != EntryState::AwaitAck || !due(now, e.ackDeadlineMs)) continue;
        if (e.attempts < config_.attemptsPerNeighbour) {
            // DDS: one retransmission with the same sequence number.
            e.state = EntryState::Ready;
            e.readyAtMs = now + backoffMs(e);
            ++stats_.retries;
            emit(EventKind::Retry, &e.header, e.payload, e.nextHop, e.attempts);
            continue;
        }
        emit(EventKind::TransactionFailed, &e.header, e.payload, e.nextHop, e.attempts);
        const uint16_t failed = e.nextHop;
        markTried(e, failed);
        e.hopAssigned = false;
        neighbourFailed(failed, now);
        if (!e.downlink && e.transmissions >= config_.maxTransmissionsPerMessage && trustedUplinkHops() != 0U) {
            ++stats_.dropNoRoute; // tries window used up on working links: discard (DDS)
            emit(EventKind::Dropped, &e.header, e.payload, failed, e.transmissions, DropReason::NoRoute);
            freeEntry(e);
            continue;
        }
        if (e.downlink) {
            if (!e.floodTried) startFlood(e, now);
            else handleNoHop(e, now);
            continue;
        }
        if (pickUplinkHop(e, now)) {
            ++stats_.alternates;
            e.state = EntryState::Ready;
            e.readyAtMs = now + backoffMs(e);
            emit(EventKind::Alternate, &e.header, e.payload, e.nextHop);
        } else {
            handleNoHop(e, now);
        }
    }
}

void Engine::revisitWaiting(uint32_t now)
{
    for (auto& e : queue_) {
        if (e.state != EntryState::WaitRoute || !due(now, e.readyAtMs)) continue;
        if (pickUplinkHop(e, now)) {
            e.state = EntryState::Ready;
            e.readyAtMs = now + randomBetween(config_.forwardJitterMinMs, config_.forwardJitterMaxMs);
        } else {
            e.readyAtMs = now + randomBetween(config_.routeRetryMs / 2U, config_.routeRetryMs + config_.routeRetryMs / 2U);
        }
    }
}

bool Engine::hopUsable(const QueueEntry& e) const
{
    if (!e.hopAssigned) return false;
    if (e.downlink) return true;
    const int n = findNeighbour(e.nextHop);
    return n >= 0 && eligibleParent(neighbours_[n], true);
}

bool Engine::transmitEntry(QueueEntry& e, uint32_t now)
{
    if (!e.broadcast && !e.downlink && !hopUsable(e)) {
        if (!pickUplinkHop(e, now)) {
            handleNoHop(e, now);
            return false;
        }
    }
    FrameHeader h = e.header;
    h.source = config_.address;
    h.destination = e.broadcast ? kBroadcastAddress : e.nextHop;
    h.flood = e.broadcast;
    uint8_t payload[kMaxPayloadLength];
    memcpy(payload, e.payload, h.payloadLength);
    if (h.type == MessageType::Command && h.payloadLength >= kCommandLifetimeLength) {
        // DDS expiry count: the remaining lifetime travels with the command.
        if (due(now, e.expiresMs)) {
            ++stats_.dropExpired;
            emit(EventKind::Expired, &e.header, e.payload, e.nextHop, 0, DropReason::Expired);
            freeEntry(e);
            return false;
        }
        uint32_t seconds = (e.expiresMs - now) / 1000U;
        if (seconds == 0U) seconds = 1U;
        if (seconds > 0xFFFFU) seconds = 0xFFFFU;
        putU16(payload, static_cast<uint16_t>(seconds));
    }
    uint8_t frame[kMaxFrameLength];
    const size_t length = encodeFrame(h, payload, frame, sizeof(frame));
    if (length == 0U) {
        emit(EventKind::Dropped, &e.header, e.payload, e.nextHop, 0, DropReason::NoRoute);
        freeEntry(e);
        return false;
    }
    if (!host_.radioTransmit(frame, length)) {
        e.readyAtMs = now + 20U;
        return false;
    }
    ++stats_.framesSent;
    txBusyUntilMs_ = now + airtimeMs(length);
    if (e.broadcast) {
        ++stats_.floodsSent;
        emit(EventKind::FloodSent, &e.header, e.payload, kBroadcastAddress, h.hopCount);
        if (e.copiesLeft > 0U) {
            // Flood frames are not ACKed: a second copy at another random moment
            // survives a collision between hidden routers (flow scenario 8).
            --e.copiesLeft;
            e.readyAtMs = now + airtimeMs(length) + randomBetween(config_.floodJitterMaxMs / 4U, config_.floodJitterMaxMs);
            return true;
        }
        freeEntry(e);
        return true;
    }
    ++e.attempts;
    if (e.transmissions < 255U) ++e.transmissions;
    e.state = EntryState::AwaitAck;
    e.ackDeadlineMs = txBusyUntilMs_ + config_.ackTimeoutMs;
    // Stop-and-wait: transmitting again before the ACK is back would deafen this
    // half-duplex radio to it. Wait for the ACK's airtime plus a margin.
    ackGuardUntilMs_ = txBusyUntilMs_ + airtimeMs(kHeaderLength + kSecurityHeaderLength + 2U + kCrcLength) +
                       config_.ackGuardMarginMs;
    emit(EventKind::FrameSent, &e.header, e.payload, e.nextHop, e.attempts);
    return true;
}

void Engine::scheduleBeacon(uint32_t now, uint32_t maxDelayMs)
{
    nextBeaconMs_ = now + randomBetween(0, maxDelayMs);
    beaconArmed_ = true;
}

bool Engine::transmitBeacon(uint32_t now, bool withdrawal)
{
    uint8_t body[kBeaconPayloadLength] = {};
    uint32_t utc = 0;
    const bool utcValid = config_.role == Role::Gateway && host_.utcNow(utc);
    putU16(body, withdrawal ? 0U : gatewayId());
    body[2] = withdrawal ? kNoRank : rank_;
    putU16(body + 3, (config_.role == Role::Gateway || withdrawal) ? 0U : parentAddress());
    body[5] = static_cast<uint8_t>((utcValid ? kBeaconFlagUtcValid : 0U) |
                                   (freeEntries() > 2U && !withdrawal ? kBeaconFlagAccepting : 0U));
    putU32(body + 6, utcValid ? utc : 0U);
    const size_t children = childCount(now);
    body[10] = static_cast<uint8_t>(children > 255U ? 255U : children);
    FrameHeader h;
    h.type = MessageType::Beacon;
    h.network = config_.network;
    h.source = config_.address;
    h.destination = kBroadcastAddress;
    h.origin = config_.address;
    h.finalDestination = kBroadcastAddress;
    h.sequence = nextSequence(1);
    h.hopCount = 0;
    h.payloadLength = kBeaconPayloadLength;
    uint8_t frame[kMaxFrameLength];
    const size_t length = encodeFrame(h, body, frame, sizeof(frame));
    if (length == 0U || !host_.radioTransmit(frame, length)) return false;
    ++stats_.framesSent;
    ++stats_.beaconsSent;
    txBusyUntilMs_ = now + airtimeMs(length);
    emit(EventKind::BeaconSent, &h, body, kBroadcastAddress, body[2]);
    if (withdrawal) {
        withdrawalPending_ = false;
        return true;
    }
    const uint32_t jitter = config_.beaconIntervalMs * config_.beaconJitterPercent / 100U;
    nextBeaconMs_ = now + config_.beaconIntervalMs - jitter + randomBetween(0, 2U * jitter);
    return true;
}

void Engine::poll(uint32_t nowMs)
{
    if (!started_) return;
    ageNeighbours(nowMs);
    expireEntries(nowMs);
    handleAckTimeouts(nowMs);
    revisitWaiting(nowMs);
    if (!due(nowMs, txBusyUntilMs_) || !due(nowMs, ackGuardUntilMs_) || !host_.radioReady()) return;
    if (transmitAck(nowMs)) return; // ACKs first, without jitter
    if (withdrawalPending_) {
        transmitBeacon(nowMs, true);
        return;
    }
    int best = -1;
    for (size_t i = 0; i < ROUTING_QUEUE_CAPACITY; ++i) {
        const QueueEntry& e = queue_[i];
        if (e.state != EntryState::Ready || !due(nowMs, e.readyAtMs)) continue;
        if (best < 0 || e.priority < queue_[best].priority ||
            (e.priority == queue_[best].priority &&
             static_cast<int32_t>(e.readyAtMs - queue_[best].readyAtMs) < 0))
            best = static_cast<int>(i);
    }
    const bool beaconDue = beaconArmed_ && due(nowMs, nextBeaconMs_) &&
                           (config_.role == Role::Gateway || parent_ >= 0);
    if (beaconDue && (best < 0 || queue_[best].priority >= 2U)) {
        transmitBeacon(nowMs, false);
        return;
    }
    if (best >= 0) transmitEntry(queue_[best], nowMs);
}

uint32_t Engine::nextEventMs(uint32_t nowMs) const
{
    uint32_t next = nowMs + 3600000U;
    bool txWork = withdrawalPending_;
    for (const auto& a : acks_) txWork = txWork || a.used;
    const uint32_t radioFree = due(txBusyUntilMs_, ackGuardUntilMs_) ? txBusyUntilMs_ : ackGuardUntilMs_;
    if (txWork) earliest(nowMs, radioFree, next);
    for (const auto& e : queue_) {
        if (e.state == EntryState::Free) continue;
        earliest(nowMs, e.expiresMs, next);
        if (e.state == EntryState::Ready) {
            const uint32_t at = due(e.readyAtMs, radioFree) ? e.readyAtMs : radioFree;
            earliest(nowMs, at, next);
        }
        if (e.state == EntryState::AwaitAck) earliest(nowMs, e.ackDeadlineMs, next);
        if (e.state == EntryState::WaitRoute) earliest(nowMs, e.readyAtMs, next);
    }
    if (beaconArmed_ && (config_.role == Role::Gateway || parent_ >= 0)) {
        const uint32_t at = due(nextBeaconMs_, radioFree) ? nextBeaconMs_ : radioFree;
        earliest(nowMs, at, next);
    }
    const uint32_t interval = config_.beaconIntervalMs * (100U + config_.beaconJitterPercent) / 100U;
    for (const auto& n : neighbours_)
        if (n.used) {
            const uint32_t since = n.state == NeighbourState::Active &&
                                   static_cast<int32_t>(n.lastHeardMs - n.lastBeaconMs) > 0 ? n.lastHeardMs : n.lastBeaconMs;
            earliest(nowMs, since + interval * (n.missedCounted + 1U), next);
        }
    for (const auto& r : assemblies_)
        if (r.used) earliest(nowMs, r.expiresMs, next);
    if (!due(nowMs, receiveWindowUntilMs_)) earliest(nowMs, receiveWindowUntilMs_, next);
    return next;
}

} // namespace Routing
