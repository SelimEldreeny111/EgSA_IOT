/** @file MqttTopicRouting.h @brief Strict routing within one company/region. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace MqttTopicRouting {
/** @brief Restrict configured topic segments to unambiguous ASCII identifiers. */
constexpr bool validSegment(const char* value) {
    if (!value[0]) return false;
    for (size_t i = 0U; value[i]; ++i) {
        const char c = value[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return true;
}
/** @brief Stringification must produce the same canonical decimal ID as payload. */
constexpr bool validNodeLiteral(const char* text) {
    if (text[0] < '1' || text[0] > '9') return false;
    uint32_t value = 0U;
    for (size_t i = 0U; text[i]; ++i) {
        if (i >= 5U || text[i] < '0' || text[i] > '9') return false;
        value = value * 10U + static_cast<uint32_t>(text[i] - '0');
    }
    return value <= 65535U;
}
/** @brief Parse only prefix/node/cmd or prefix/broadcast; reject aliases. */
inline bool parseCommand(const char* topic, const char* prefix,
                         uint16_t& node, bool& broadcast) {
    node = 0U;
    broadcast = false;
    const size_t length = strlen(prefix);
    if (strncmp(topic, prefix, length) != 0 || topic[length] != '/') return false;
    const char* target = topic + length + 1U;
    if (strcmp(target, "broadcast") == 0) { broadcast = true; return true; }
    const char* slash = strchr(target, '/');
    if (!slash || strcmp(slash, "/cmd") != 0 || target[0] == '0') return false;
    const size_t digits = static_cast<size_t>(slash - target);
    if (!digits || digits > 5U) return false;
    uint32_t value = 0U;
    for (size_t i = 0U; i < digits; ++i) {
        if (target[i] < '0' || target[i] > '9') return false;
        value = value * 10U + static_cast<uint32_t>(target[i] - '0');
    }
    if (!value || value > 65535U) return false;
    node = static_cast<uint16_t>(value);
    return true;
}

/** @brief Parse 1..maxDigits decimal digits without a leading zero; returns the characters used, 0 if invalid. */
inline size_t parseDecimal(const char* text, size_t maxDigits, uint32_t& value) {
    value = 0U;
    size_t digits = 0U;
    while (text[digits] >= '0' && text[digits] <= '9') {
        if (++digits > maxDigits) return 0U;
        value = value * 10U + static_cast<uint32_t>(text[digits - 1U] - '0');
    }
    return (digits && text[0] != '0') ? digits : 0U;
}

/**
 * @brief Routed LoRa gateway (WIOT_ROUTING_DESIGN.md section 8): accept only
 *        prefix/gateway/<gateway>/cmd/<node> and prefix/gateway/<gateway>/broadcast
 *        addressed to this gateway. Nodes are 10-bit routing addresses 1..1022.
 */
inline bool parseGatewayCommand(const char* topic, const char* prefix, uint16_t gateway,
                                uint16_t& node, bool& broadcast) {
    node = 0U;
    broadcast = false;
    const size_t length = strlen(prefix);
    if (strncmp(topic, prefix, length) != 0 || strncmp(topic + length, "/gateway/", 9U) != 0) return false;
    const char* cursor = topic + length + 9U;
    uint32_t value = 0U;
    const size_t gatewayDigits = parseDecimal(cursor, 4U, value);
    if (!gatewayDigits || value != gateway) return false;
    cursor += gatewayDigits;
    if (strcmp(cursor, "/broadcast") == 0) { broadcast = true; return true; }
    if (strncmp(cursor, "/cmd/", 5U) != 0) return false;
    cursor += 5U;
    const size_t nodeDigits = parseDecimal(cursor, 4U, value);
    if (!nodeDigits || cursor[nodeDigits] != '\0' || value < 1U || value > 1022U) return false;
    node = static_cast<uint16_t>(value);
    return true;
}
}
