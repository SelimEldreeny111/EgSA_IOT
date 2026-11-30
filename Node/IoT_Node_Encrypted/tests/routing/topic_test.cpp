/**
 * @file topic_test.cpp
 * @brief Gateway-scoped command topics of a routed gateway (MqttTopicRouting.h, design section 8).
 */
#include "../../src/comm/MqttTopicRouting.h"

#include <cstdio>
#include <string>

namespace {
int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& name)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name.c_str());
    (ok ? g_pass : g_fail)++;
}

const char* kPrefix = "wiot/Company_1/Region_1";

bool accepts(const char* topic, uint16_t gateway, uint16_t node, bool broadcast)
{
    uint16_t n = 999U;
    bool b = !broadcast;
    return MqttTopicRouting::parseGatewayCommand(topic, kPrefix, gateway, n, b) && n == node && b == broadcast;
}

bool rejects(const char* topic, uint16_t gateway = 7U)
{
    uint16_t n = 0U;
    bool b = false;
    return !MqttTopicRouting::parseGatewayCommand(topic, kPrefix, gateway, n, b) && n == 0U && !b;
}
} // namespace

int main()
{
    check(accepts("wiot/Company_1/Region_1/gateway/7/cmd/12", 7U, 12U, false), "unicast for this gateway");
    check(accepts("wiot/Company_1/Region_1/gateway/7/cmd/1022", 7U, 1022U, false), "highest routing address");
    check(accepts("wiot/Company_1/Region_1/gateway/1022/cmd/1", 1022U, 1U, false), "four-digit gateway ID");
    check(accepts("wiot/Company_1/Region_1/gateway/7/broadcast", 7U, 0U, true), "broadcast for this gateway");
    check(rejects("wiot/Company_1/Region_1/gateway/8/cmd/12"), "another gateway's command");
    check(rejects("wiot/Company_1/Region_1/gateway/8/broadcast"), "another gateway's broadcast");
    check(rejects("wiot/Company_1/Region_1/gateway/07/cmd/12"), "leading zero in gateway ID");
    check(rejects("wiot/Company_1/Region_1/gateway/7/cmd/012"), "leading zero in node ID");
    check(rejects("wiot/Company_1/Region_1/gateway/7/cmd/0"), "node 0 (the server sink)");
    check(rejects("wiot/Company_1/Region_1/gateway/7/cmd/1023"), "node 1023 (broadcast address)");
    check(rejects("wiot/Company_1/Region_1/gateway/7/cmd/65535"), "node above the 10-bit range");
    check(rejects("wiot/Company_1/Region_1/gateway/7/cmd/12/extra"), "extra segment");
    check(rejects("wiot/Company_1/Region_1/gateway/7/cmd/"), "missing node");
    check(rejects("wiot/Company_1/Region_1/gateway/7/cmd/1a"), "non-decimal node");
    check(rejects("wiot/Company_1/Region_1/gateway/7/status"), "gateway status topic");
    check(rejects("wiot/Company_1/Region_1/gateway/7/broadcast/x"), "broadcast with extra segment");
    check(rejects("wiot/Company_1/Region_1/12/cmd"), "legacy node topic on a routed gateway");
    check(rejects("wiot/Company_1/Region_1/broadcast"), "legacy broadcast on a routed gateway");
    check(rejects("wiot/Company_1/Region_2/gateway/7/cmd/12"), "another region");
    check(rejects("wiot/Company_1/Region_1/gatewayX/7/cmd/12"), "near-miss gateway segment");
    // The legacy parser is unchanged for direct-MQTT nodes and legacy gateways.
    uint16_t node = 0U;
    bool broadcast = false;
    check(MqttTopicRouting::parseCommand("wiot/Company_1/Region_1/12/cmd", kPrefix, node, broadcast) && node == 12U,
          "legacy unicast still parses");
    std::printf("%s %d checks passed, %d failed\n", g_fail ? "FAIL" : "PASS", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
