/**
 * @file RoutingPools.h
 * @brief Routing-engine pool sizes per firmware role (design section 9).
 *
 * Included by routing/RoutingEngine.h in Arduino builds only, so every firmware
 * translation unit sees the same engine layout; host tools use the defaults.
 */
#ifndef WIOT_ROUTING_POOLS_H
#define WIOT_ROUTING_POOLS_H

#include "AppConfig.h"

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
// A gateway queues only commands (they arrive one at a time from MQTT) and its
// beacons; uplinks are delivered, not queued. 8 entries instead of the router's
// 20 give the gateway, the tightest RAM user, about 3.4 KB more stack.
#ifndef ROUTING_QUEUE_CAPACITY
#define ROUTING_QUEUE_CAPACITY 8
#endif
#endif

#endif
