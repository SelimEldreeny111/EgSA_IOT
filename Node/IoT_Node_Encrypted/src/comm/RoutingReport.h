/**
 * @file RoutingReport.h
 * @brief Routed-LoRa health, topology and traffic messages for the server's
 *        Routing tab (Documentation/Routing/WIOT_ROUTING_DESIGN.md, sections 8, 10).
 *
 * Sensor nodes and routers add Routing_Node to every STATUS. A gateway publishes
 * Gateway_Topology pages and Gateway_Traffic batches on its gateway topics. Every
 * message fits one encrypted envelope (AppConfig::kCodecBufferSize).
 */
#ifndef WIOT_ROUTING_REPORT_H
#define WIOT_ROUTING_REPORT_H

#include "../config/AppConfig.h"
#include "../generated/sensor.pb.h"

#include <stddef.h>
#include <stdint.h>

#if APP_LORA_ROUTING && APP_HAS_LORA
namespace RoutingReport
{
/** @brief This device's routing health; false before the radio is started. */
bool fillHealth(Routing_Node& out, uint32_t nowMs);

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
/** @brief Routes listed on page 0 (which also carries health and neighbours). */
constexpr size_t kRoutesOnFirstPage = 8U;
/** @brief Routes on every later page. */
constexpr size_t kRoutesPerPage = 22U;
/** @brief Traffic records in one batch at most (smaller when records are large). */
constexpr size_t kMaxTrafficRecords = 24U;

/** @brief Live routes now in the gateway's table. */
size_t liveRouteCount(uint32_t nowMs);
/** @brief Pages needed for @p routes routes. */
size_t topologyPages(size_t routes);
/** @brief Encode and encrypt one topology page. */
bool encodeTopologyPage(size_t page, size_t pages, uint32_t sequence, uint64_t uptimeMs, uint32_t nowMs,
                        uint8_t* out, size_t capacity, size_t& length);
/**
 * @brief Encode and encrypt the oldest unpublished traffic records.
 * @param taken Records included; drop them with dropLoraTrafficRecords() once published.
 * @return False when there is nothing to send or encoding failed.
 */
bool encodeTrafficBatch(uint32_t batchSequence, uint64_t uptimeMs, uint32_t nowMs,
                        uint8_t* out, size_t capacity, size_t& length, size_t& taken);
#endif
} // namespace RoutingReport
#endif

#endif
