/**
 * @file routing_config_test.cpp
 * @brief Serial console routing settings (settings record version 2, design 5.9):
 *        menu options, ranges, the router power rule, persistence and the
 *        upgrade of a version-1 record. Built for a routed sensor node and a
 *        routed gateway (run_tests.ps1).
 */
#include "../../src/config/RuntimeConfig.h"
#include "../../src/config/SerialConfig.h"
#include "../../src/platform/Watchdog.h"
#include <EEPROM.h>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <string>

HardwareSerial SerialMon;
extern const char kMqttServer[] = "broker.example.org";

namespace {
std::array<uint8_t, E2END + 1> flash{};
std::array<uint8_t, E2END + 1> buffer{};
unsigned commits = 0;
uint32_t now = 0;

bool send(const std::string& bytes)
{
    SerialMon.input.insert(SerialMon.input.end(), bytes.begin(), bytes.end());
    bool open;
    do { open = SerialConfig::service(); } while (SerialMon.available());
    return open;
}

bool printed(const char* text) { return SerialMon.output.str().find(text) != std::string::npos; }

void save()
{
    try {
        send("save\n");
        assert(false && "a valid save restarts the device");
    } catch (const SoftwareReset&) {}
}

uint32_t crc32(const uint8_t* bytes, size_t length)
{
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320UL : 0U);
    }
    return ~crc;
}
} // namespace

void eeprom_buffer_fill() { buffer = flash; }
uint8_t eeprom_buffered_read_byte(uint32_t address) { return buffer.at(address); }
void eeprom_buffered_write_byte(uint32_t address, uint8_t value) { buffer.at(address) = value; }
void eeprom_buffer_flush() { flash = buffer; ++commits; }
uint32_t millis() { return now; }
void delay(uint32_t ms) { now += ms; }
void serviceHardwareWatchdog(WatchdogStage) {}

int main()
{
    flash.fill(0xFF);
    assert(RuntimeConfig::load() == RuntimeConfig::LoadResult::Defaults);
    const auto defaults = RuntimeConfig::active();
    assert(defaults.loraRouter == APP_LORA_ROUTER && defaults.routingHopLimit == APP_ROUTING_HOP_LIMIT &&
           defaults.routingBeaconSeconds == APP_ROUTING_BEACON_SECONDS &&
           defaults.routingCommandLifetimeSeconds == APP_ROUTING_COMMAND_LIFETIME_SECONDS &&
           defaults.routingTopologySeconds == APP_ROUTING_TOPOLOGY_SECONDS);
    SerialConfig::begin(false);
    assert(send("config\n"));
    assert(printed("25. Routing hop limit") && printed("26. Routing beacon interval"));

#if APP_HAS_SENSORS
    // Routed sensor node: router role, hop limit and beacon interval; no gateway-only settings.
    assert(printed("24. LoRa router") && !printed("27. Command lifetime"));
    assert(send("25\n8\n") && printed("Invalid value"));          // hop limit is 1..7
    assert(send("\x1B"));
    assert(send("26\n5\n") && send("\x1B"));                       // beacon below 10 s rejected
    assert(send("24\n1\n25\n5\n26\n120\n6\n1\n"));                 // router, but RTC_PERIODIC
    assert(send("save\n") && printed("A router listens all the time") && !commits);
    assert(send("6\n0\n"));                                        // NORMAL
    save();
    assert(commits == 1 && RuntimeConfig::load() == RuntimeConfig::LoadResult::Saved);
    const auto& saved = RuntimeConfig::active();
    assert(saved.loraRouter == 1 && saved.routingHopLimit == 5 && saved.routingBeaconSeconds == 120 &&
           saved.powerMode == APP_COMPONENT_MODE_NORMAL);
#else
    // Routed gateway: command lifetime and topology interval; no router role, no WOR transmit.
    assert(printed("27. Command lifetime") && printed("28. Topology report interval"));
    assert(!printed("24. LoRa router") && !printed("Wake-on-Radio transmit"));
    assert(send("27\n30\n") && printed("Invalid value"));          // a lifetime below 60 s
    assert(send("\x1B"));
    assert(send("27\n3600\n28\n120\n25\n4\n"));
    save();
    assert(commits == 1 && RuntimeConfig::load() == RuntimeConfig::LoadResult::Saved);
    const auto& saved = RuntimeConfig::active();
    assert(saved.routingCommandLifetimeSeconds == 3600 && saved.routingTopologySeconds == 120 &&
           saved.routingHopLimit == 4 && !saved.loraRouter);
    auto wor = saved;
    wor.gatewayWor = 1;
    assert(RuntimeConfig::validate(wor) != nullptr);               // WOR transmit is not routed
#endif

    // A record written by version-1 firmware (316-byte settings) still loads; the
    // routing settings take their defaults until the next save writes version 2.
    {
        RuntimeConfig::Settings old = RuntimeConfig::defaults();
        old.nodeId = 33;
        old.gatewayId = 33;
        std::array<uint8_t, 8 + 316 + 4> record{};
        const uint32_t magic = 0x57434647UL;
        const uint16_t version = 1U, size = 316U;
        memcpy(&record[0], &magic, 4);
        memcpy(&record[4], &version, 2);
        memcpy(&record[6], &size, 2);
        memcpy(&record[8], &old, 316);
        const uint32_t crc = crc32(record.data(), 8 + 316);
        memcpy(&record[8 + 316], &crc, 4);
        std::copy(record.begin(), record.end(), flash.begin() + 256);
        assert(RuntimeConfig::load() == RuntimeConfig::LoadResult::Saved);
        const auto& upgraded = RuntimeConfig::active();
        assert(upgraded.nodeId == 33 && upgraded.gatewayId == 33);
        assert(upgraded.loraRouter == APP_LORA_ROUTER && upgraded.routingHopLimit == APP_ROUTING_HOP_LIMIT &&
               upgraded.routingCommandLifetimeSeconds == APP_ROUTING_COMMAND_LIFETIME_SECONDS);
        flash[256 + 20] ^= 1;                                       // corrupted: rejected
        assert(RuntimeConfig::load() == RuntimeConfig::LoadResult::Invalid);
    }
    std::cout << "PASS: routing settings, ranges, router power rule, persistence, version-1 upgrade\n";
}
