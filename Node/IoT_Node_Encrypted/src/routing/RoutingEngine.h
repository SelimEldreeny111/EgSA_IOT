/**
 * @file RoutingEngine.h
 * @brief WIOT LoRa routing core: discovery, parent choice, hop-by-hop ACK and
 *        retry, reverse paths, bounded floods and sleeping-child mailboxes.
 *
 * Implements DDS-SF-14-00-24 with the "V5 + review fixes" of the seniors' flow
 * (see Documentation/Routing/WIOT_ROUTING_DESIGN.md, sections 3-6).
 *
 * The engine is a non-blocking state machine. The firmware (or the simulator)
 * feeds it complete frames with onFrame(), calls poll() often, and provides the
 * radio, clock-free randomness, delivery and counter storage through Host.
 * Every table is a fixed pool; nothing is allocated at run time.
 */
#ifndef WIOT_ROUTING_ENGINE_H
#define WIOT_ROUTING_ENGINE_H

#include "RoutingFrame.h"

// Firmware builds size the pools per role (config/RoutingPools.h); host tools and
// the simulator use the defaults below.
#if defined(ARDUINO) && defined(__has_include)
#if __has_include("../config/RoutingPools.h")
#include "../config/RoutingPools.h"
#endif
#endif

#ifndef ROUTING_MAX_NEIGHBOURS
#define ROUTING_MAX_NEIGHBOURS 6
#endif
#ifndef ROUTING_QUEUE_CAPACITY
#define ROUTING_QUEUE_CAPACITY 20
#endif
#ifndef ROUTING_REVERSE_ROUTES
#define ROUTING_REVERSE_ROUTES 128
#endif
#ifndef ROUTING_DUPLICATE_ENTRIES
#define ROUTING_DUPLICATE_ENTRIES 128
#endif
#ifndef ROUTING_REASSEMBLY_SLOTS
#define ROUTING_REASSEMBLY_SLOTS 4
#endif
#ifndef ROUTING_PENDING_ACKS
#define ROUTING_PENDING_ACKS 6
#endif

namespace Routing {

enum class Role : uint8_t { Leaf = 0, Router = 1, Gateway = 2 };

constexpr uint8_t kNoRank = 0xFFU;
constexpr uint32_t kCounterBlock = 100U; ///< Default DATA values reserved per persistent write.

/** @brief Parameters (design section 13, D11). All times in milliseconds. */
struct Config {
    Role role = Role::Leaf;
    uint16_t address = 1;
    uint8_t network = 1;
    uint32_t beaconIntervalMs = 90000U;
    uint8_t beaconJitterPercent = 10U;
    uint32_t routerFirstBeaconMaxMs = 10000U; ///< First router beacon after it gets a parent.
    uint8_t missedBeaconsInactive = 3U;       ///< K
    uint8_t recoveryBeacons = 3U;             ///< of the last 4 expected
    uint8_t failedTransactionsInactive = 3U;
    /// A parent with no better-ranked replacement is declared dead by failed hops only
    /// after this much silence: one still heard is congested (broadcast reply bursts).
    /// Just over one beacon interval (90 s +10 %): a silent parent has missed a beacon.
    uint32_t parentSilenceMs = 100000U;
    uint32_t ackTimeoutMs = 600U;             ///< A, counted after the frame left the radio
    uint32_t ackGuardMarginMs = 150U;         ///< stay silent this long after an ACK could return
    uint8_t attemptsPerNeighbour = 2U;        ///< first send + one retry
    uint8_t candidateRounds = 2U;             ///< DDS "tries window"
    uint8_t hopLimit = 6U;                    ///< N
    uint32_t messageLifetimeMs = 600000U;
    uint32_t duplicateLifetimeMs = 600000U;
    uint32_t reverseRouteLifetimeMs = 1800000U; ///< 3 report periods of 10 min
    uint32_t forwardJitterMinMs = 20U;
    uint32_t forwardJitterMaxMs = 300U;
    uint32_t originJitterMaxMs = 1000U;
    /// A CMD_RESULT answering a broadcast leaves at a random time in this window, so
    /// every node of a tree does not answer in the same second (phase 3, scenario 11).
    uint32_t broadcastReplySpreadMs = 30000U;
    uint32_t retryBackoffMinMs = 250U;        ///< random backoff: wide enough that two hidden
    uint32_t retryBackoffMaxMs = 2500U;       ///< senders rarely pick the same moment again
    uint32_t floodJitterMaxMs = 6000U;        ///< spread flood copies over many airtimes
    uint8_t floodCopies = 3U;                 ///< flood copies per router (hidden routers collide)
    uint32_t routeRetryMs = 30000U;           ///< buffered uplink: try the neighbours again after this
    uint8_t maxTransmissionsPerMessage = 8U;  ///< DDS tries window: then the message is discarded
    uint32_t airtimeBaseMs = 100U;            ///< planning model, replace with bench values
    uint32_t airtimePerByteUs = 3400U;
    bool sleepy = false;                      ///< leaf sleeps between reports
    uint32_t receiveWindowMs = 2000U;         ///< sleepy leaf listens after an ACKed uplink
    uint32_t reassemblyTimeoutMs = 60000U;
    uint8_t applicationSecurityVersion = kSecuritySuiteAesCbcEnvelope;
    uint8_t applicationSecurityFlags = SecurityFlag::kEncrypted;
    /// Sequence values reserved per persistent write (flow scenario 9 fix). Beacons
    /// use a larger block: every write erases the EEPROM flash sector.
    uint32_t dataCounterBlock = kCounterBlock;
    uint32_t beaconCounterBlock = 1000U;
};

/** @brief A complete message for this node (gateway: every uplink; node: commands). */
struct Delivery {
    MessageType type;
    uint16_t origin;
    uint16_t sequence;
    uint16_t previousHop;
    uint16_t finalDestination;
    uint8_t hopCount;        ///< remaining hop budget on arrival
    bool sleepyOrigin;
    bool flood;
    const uint8_t* payload;  ///< command lifetime prefix already removed
    size_t length;
    uint32_t lifetimeRemainingMs; ///< commands only
};

enum class EventKind : uint8_t {
    FrameSent, FrameReceived, AckSent, AckReceived, Retry, Alternate,
    TransactionFailed, Delivered, Duplicate, Dropped, ParentChanged, ParentLost,
    NeighbourActive, NeighbourInactive, BeaconSent, BeaconDiscarded, FloodSent,
    MailboxHeld, MailboxReleased, RouteLearned, Expired,
};

enum class DropReason : uint8_t { None, QueueFull, HopLimit, NoRoute, Expired, Loop, Reassembly, HostRefused };

struct Event {
    EventKind kind;
    MessageType type;
    uint16_t origin;
    uint16_t finalDestination; ///< kSinkAddress for uplinks, the target for commands
    uint16_t sequence;
    uint8_t fragment;   ///< 0xFF when not fragmented
    uint16_t peer;      ///< neighbour involved (next hop, previous hop, new parent ...)
    uint8_t value;      ///< attempt number, ACK status, rank ...
    DropReason reason;
};

struct Stats {
    uint32_t framesSent = 0, framesReceived = 0, badFrames = 0;
    uint32_t acksSent = 0, acksReceived = 0, retries = 0, alternates = 0, transactionFailures = 0;
    uint32_t forwarded = 0, delivered = 0, duplicates = 0;
    uint32_t dropQueueFull = 0, dropHopLimit = 0, dropNoRoute = 0, dropExpired = 0;
    uint32_t floodsSent = 0, parentChanges = 0, beaconsSent = 0, beaconsDiscarded = 0;
    uint32_t mailboxHeld = 0, mailboxReleased = 0;
    uint32_t inactiveByFailures = 0, inactiveBySilence = 0, parentLost = 0, parentSwitches = 0;
    uint32_t inactivationsDeferred = 0; ///< failing parent kept because it was still heard
    uint8_t queuePeak = 0;
};

enum class NeighbourState : uint8_t { Active, Inactive };

struct Neighbour {
    bool used = false;
    uint16_t address = 0;
    uint16_t gateway = 0;
    uint16_t parent = 0;
    uint8_t rank = kNoRank;
    uint16_t lastSequence = 0;
    uint32_t lastBeaconMs = 0;
    uint32_t lastHeardMs = 0;   ///< any frame from it: liveness, not rank
    uint8_t history = 0;        ///< last 4 expected beacons, bit 0 newest
    uint8_t missedCounted = 0;
    uint8_t failures = 0;       ///< consecutive failed transactions
    bool accepting = true;      ///< beacon flag: queue has room for children's traffic
    NeighbourState state = NeighbourState::Active;
};

struct ReverseRoute {
    bool used = false;
    uint16_t origin = 0;
    uint16_t nextHop = 0;
    uint16_t lastSequence = 0;
    bool sequenceKnown = false;
    uint32_t expiresMs = 0;
    bool sleepy = false;        ///< direct child that sleeps between reports
    bool direct = false;        ///< origin is a direct child
};

/**
 * @brief What a sleeping leaf keeps across a Standby reset (design 5.6).
 *
 * The DATA counter always lies within its persisted reservation block, so its
 * low 7 bits identify it again (blocks of at most 127). The whole state packs
 * into one 32-bit RTC backup word: parent 10 bits, parent rank 3 bits (7 = no
 * parent), counter 7 bits and a CRC-12.
 */
struct WarmState {
    uint16_t parent = 0;          ///< 0 = no parent (the counter is still kept)
    uint8_t parentRank = kNoRank; ///< 0..6 when parent != 0
    uint8_t counterLow = 0;       ///< low 7 bits of the next DATA sequence value
};

/** @brief Pack for one RTC backup register; never returns 0. */
uint32_t packWarmState(const WarmState& state);
/** @brief Unpack and check; false for 0, a corrupted word or impossible values. */
bool unpackWarmState(uint32_t word, WarmState& state);

/** @brief Services the engine needs from the firmware or the simulator. */
class Host {
public:
    virtual ~Host() {}
    virtual uint32_t random32() = 0;
    /** @brief True when a transmission can start now: radio idle, nothing being received. */
    virtual bool radioReady() = 0;
    /** @brief Start sending one complete frame; false if the radio refused it. */
    virtual bool radioTransmit(const uint8_t* frame, size_t length) = 0;
    virtual void deliver(const Delivery& delivery) = 0;
    /** @brief Gateway: room to store one more uplink (outbox). */
    virtual bool canAcceptUplink(MessageType, uint16_t) { return true; }
    /** @brief Last persisted counter reservation of a space (0 = DATA, 1 = BEACON); 0 if none. */
    virtual uint32_t loadCounterReservation(uint8_t) { return 0U; }
    virtual bool saveCounterReservation(uint8_t, uint32_t) { return true; }
    /** @brief Gateway with trusted time: UTC seconds for beacons. */
    virtual bool utcNow(uint32_t&) { return false; }
    virtual void event(const Event&) {}
};

class Engine {
public:
    Engine(const Config& config, Host& host);

    void begin(uint32_t nowMs);
    /**
     * @brief Leaf waking from Standby: adopt the stored parent at once (no wait for a
     * beacon) and continue the DATA counter inside its persisted reservation, so a
     * wake writes no EEPROM. A stale parent is replaced by the normal failure rules.
     */
    void begin(uint32_t nowMs, const WarmState& warm);
    /** @brief Leaf: the state to keep before entering Standby. */
    WarmState warmState() const;
    /** @brief A complete frame from the radio (FrameParser output). */
    void onFrame(const uint8_t* frame, size_t length, uint32_t nowMs);
    /** @brief Leaf/router: queue an own DATA, STATUS or CMD_RESULT for the server. */
    bool sendUplink(MessageType type, const uint8_t* payload, size_t length, uint32_t nowMs);
    /** @brief Gateway: queue a command for @p target (or kBroadcastAddress). */
    bool sendDownlink(uint16_t target, const uint8_t* payload, size_t length,
                      uint32_t lifetimeMs, uint32_t nowMs);
    /** @brief Timers, retries and at most one transmission. Call every loop pass. */
    void poll(uint32_t nowMs);
    /** @brief Earliest time poll() has work (for sleep decisions and the simulator). */
    uint32_t nextEventMs(uint32_t nowMs) const;

    const Config& config() const { return config_; }
    bool hasParent() const { return config_.role != Role::Gateway && parent_ >= 0; }
    uint16_t parentAddress() const;
    uint8_t rank() const { return rank_; }
    uint16_t gatewayId() const;
    /** @brief Leaf: keep the receiver on (queued work or post-uplink window). */
    bool wantsReceiver(uint32_t nowMs) const;
    size_t queueDepth() const;
    static constexpr size_t queueCapacity() { return ROUTING_QUEUE_CAPACITY; }
    /** @brief An ACK is owed: the radio should not be held by other work now. */
    bool hasPendingAck() const;
    size_t neighbourCount() const;
    const Neighbour& neighbour(size_t index) const { return neighbours_[index]; }
    static constexpr size_t neighbourCapacity() { return ROUTING_MAX_NEIGHBOURS; }
    const ReverseRoute& route(size_t index) const { return routes_[index]; }
    static constexpr size_t routeCapacity() { return ROUTING_REVERSE_ROUTES; }
    size_t childCount(uint32_t nowMs) const;
    const Stats& stats() const { return stats_; }
    uint32_t airtimeMs(size_t frameLength) const;

private:
    enum class EntryState : uint8_t { Free, Ready, AwaitAck, Mailbox, WaitRoute };
    struct QueueEntry {
        EntryState state = EntryState::Free;
        uint8_t priority = 3;
        bool own = false;
        bool downlink = false;
        bool broadcast = false;
        bool floodTried = false;
        uint8_t copiesLeft = 0;
        FrameHeader header;
        uint8_t payload[kMaxPayloadLength] = {};
        uint16_t nextHop = 0;
        bool hopAssigned = false;
        uint8_t attempts = 0;
        uint8_t transmissions = 0;  ///< every unicast attempt of this message
        uint8_t round = 0;
        uint16_t tried[4] = {0, 0, 0, 0};
        uint8_t triedCount = 0;
        uint32_t readyAtMs = 0;
        uint32_t ackDeadlineMs = 0;
        uint32_t expiresMs = 0;
    };
    struct DuplicateEntry {
        bool used = false;
        uint16_t origin = 0;
        uint16_t sequence = 0;
        uint8_t fragment = 0xFF;
        uint8_t kind = 0;
        uint32_t expiresMs = 0;
    };
    struct PendingAck {
        bool used = false;
        uint16_t peer = 0;
        uint16_t origin = 0;
        uint16_t sequence = 0;
        uint8_t fragment = 0xFF;
        AckStatus status = AckStatus::Accepted;
    };
    struct Reassembly {
        bool used = false;
        uint16_t origin = 0;
        uint16_t sequence = 0;
        FrameHeader header;
        uint16_t previousHop = 0;
        uint8_t count = 0;
        uint8_t receivedMask = 0;
        uint16_t lastSize = 0;
        uint32_t expiresMs = 0;
        uint8_t data[kMaxMessageLength] = {};
    };

    void start(uint32_t nowMs, const WarmState* warm);

    // Receive path
    void handleBeacon(const FrameHeader& h, const uint8_t* payload, uint32_t now);
    void handleAck(const FrameHeader& h, const uint8_t* payload, uint32_t now);
    void handleUnicast(const FrameHeader& h, const uint8_t* payload, uint32_t now);
    void handleFlood(const FrameHeader& h, const uint8_t* payload, uint32_t now);
    void deliverOrAssemble(const FrameHeader& h, const uint8_t* payload, uint32_t now);
    void deliverMessage(const FrameHeader& h, uint16_t previousHop, const uint8_t* data, size_t length, uint32_t now);
    bool reassemblyRoom(const FrameHeader& h) const;

    // Tables
    int findNeighbour(uint16_t address) const;
    int allocNeighbour(uint16_t address, uint8_t rank);
    void adoptParent(int index, uint32_t now);
    bool eligibleParent(const Neighbour& n, bool ignoreRankRule) const;
    void selectParent(uint32_t now);
    void neighbourSucceeded(uint16_t address);
    void neighbourFailed(uint16_t address, uint32_t now);
    void ageNeighbours(uint32_t now);
    int findRoute(uint16_t origin) const;
    int allocRoute(uint16_t origin, uint32_t now);
    void learnRoute(const FrameHeader& h, uint32_t now);
    void learnDirectRoute(uint16_t child, uint32_t now);
    uint32_t commandLifetimeMs(const FrameHeader& h, const uint8_t* payload) const;
    bool isDuplicate(const FrameHeader& h, const uint8_t* payload, uint32_t now) const;
    void recordDuplicate(const FrameHeader& h, const uint8_t* payload, uint32_t now);
    void queueAck(const FrameHeader& h, const uint8_t* payload, AckStatus status);

    // Queue
    int allocEntry();
    size_t freeEntries() const;
    void freeEntry(QueueEntry& e);
    void routeDownlink(QueueEntry& e, uint32_t now);
    bool pickUplinkHop(QueueEntry& e, uint32_t now);
    void handleNoHop(QueueEntry& e, uint32_t now);
    size_t eligibleUplinkHops() const;
    /// Eligible hops that have not just failed three times: only these justify
    /// discarding a message whose tries window is used up.
    size_t trustedUplinkHops() const;
    bool hopUsable(const QueueEntry& e) const;
    bool triedAlready(const QueueEntry& e, uint16_t address) const;
    void markTried(QueueEntry& e, uint16_t address);
    void startFlood(QueueEntry& e, uint32_t now);
    void releaseMailbox(uint16_t child, uint32_t now);
    void expireEntries(uint32_t now);
    void handleAckTimeouts(uint32_t now);
    void revisitWaiting(uint32_t now);
    bool transmitEntry(QueueEntry& e, uint32_t now);
    bool transmitAck(uint32_t now);
    bool transmitBeacon(uint32_t now, bool withdrawal);
    void scheduleBeacon(uint32_t now, uint32_t maxDelayMs);
    uint16_t nextSequence(uint8_t space);
    uint32_t counterBlock(uint8_t space) const;
    uint32_t randomBetween(uint32_t low, uint32_t high);
    uint32_t backoffMs(const QueueEntry& e);
    void emit(EventKind kind, const FrameHeader* h, const uint8_t* payload, uint16_t peer,
              uint8_t value = 0, DropReason reason = DropReason::None);
    void notePeak();

    Config config_;
    Host& host_;
    Neighbour neighbours_[ROUTING_MAX_NEIGHBOURS];
    ReverseRoute routes_[ROUTING_REVERSE_ROUTES];
    DuplicateEntry duplicates_[ROUTING_DUPLICATE_ENTRIES];
    size_t duplicateNext_ = 0;
    PendingAck acks_[ROUTING_PENDING_ACKS];
    QueueEntry queue_[ROUTING_QUEUE_CAPACITY];
    Reassembly assemblies_[ROUTING_REASSEMBLY_SLOTS];
    int parent_ = -1;
    uint8_t rank_ = kNoRank;
    uint32_t counter_[2] = {0, 0};
    uint32_t reservedEnd_[2] = {0, 0};
    bool beaconArmed_ = false;
    bool withdrawalPending_ = false;
    bool holdDown_ = false;          ///< after a parent loss, use only beacons heard since
    uint32_t parentLostAtMs_ = 0;
    uint8_t rankBeforeLoss_ = kNoRank;
    uint32_t nextBeaconMs_ = 0;
    uint32_t txBusyUntilMs_ = 0;
    uint32_t ackGuardUntilMs_ = 0;  ///< stop-and-wait: no transmission while our ACK may arrive
    uint32_t receiveWindowUntilMs_ = 0;
    uint32_t lastBroadcastCommandMs_ = 0;  ///< a broadcast command was delivered to the host
    bool broadcastCommandSeen_ = false;
    bool started_ = false;
    Stats stats_;
};

} // namespace Routing

#endif
