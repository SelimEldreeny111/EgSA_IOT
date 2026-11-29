#ifndef WIOT_APP_CONFIG_HPP
#define WIOT_APP_CONFIG_HPP

#include "comm/MqttTopicRouting.hpp"
#include "platform/Stm32Platform.hpp"

#include <cstddef>
#include <cstdint>

/* ===================== MQTT transport (Arduino AppConfig.h) ===================== */
// For LoRa gateway builds: false selects plain TCP, true selects native modem TLS.
#ifndef APP_MQTT_USE_TLS
#define APP_MQTT_USE_TLS false
#endif
// true for ESP8266 Non-OS AT 1.7.x. false for ESP-AT with per-link CA, CN and SNI.
#ifndef APP_MQTT_TLS_ESP_LEGACY
#define APP_MQTT_TLS_ESP_LEGACY true
#endif
// Required for SIM800L and legacy ESP8266. Set after provisioning the modem
// with a trust root that issues certificates solely for the WIOT broker.
#ifndef APP_MQTT_TLS_DEDICATED_CA_PROVISIONED
#define APP_MQTT_TLS_DEDICATED_CA_PROVISIONED false
#endif
#if (APP_MQTT_USE_TLS != 0 && APP_MQTT_USE_TLS != 1) || \
    (APP_MQTT_TLS_ESP_LEGACY != 0 && APP_MQTT_TLS_ESP_LEGACY != 1) || \
    (APP_MQTT_TLS_DEDICATED_CA_PROVISIONED != 0 && APP_MQTT_TLS_DEDICATED_CA_PROVISIONED != 1)
#error "MQTT TLS switches must be true or false"
#endif
#define APP_GATEWAY_MQTT_TLS (APP_MQTT_USE_TLS && APP_ROLE == APP_ROLE_LORA_GATEWAY)

/* ===================== Serial configuration console ===================== */
// Commissioning console on the debug UART (USART2), independent of diagnostics:
// send "config" + Enter. Settings are saved in the EEPROM image at address 256.
#ifndef APP_ENABLE_SERIAL_CONFIG
#define APP_ENABLE_SERIAL_CONFIG true
#endif
#if APP_ENABLE_SERIAL_CONFIG != 0 && APP_ENABLE_SERIAL_CONFIG != 1
#error "APP_ENABLE_SERIAL_CONFIG must be true or false"
#endif

/* ===================== Role ===================== */
#define APP_ROLE_SENSOR_NODE 1
#define APP_ROLE_LORA_GATEWAY 2
#ifndef APP_ROLE
#define APP_ROLE APP_ROLE_LORA_GATEWAY
#endif

// Sensor-node uplink, as in the Arduino firmware: over E32 LoRa to a gateway,
// or directly to the MQTT broker through the IP modem (ESP8266 or SIM800).
// The port defaults to the deployed LoRa topology; the Arduino defaults to
// MQTT_DIRECT. A gateway always uses LoRa downstream and MQTT upstream.
#define APP_UPLINK_MQTT_DIRECT 1
#define APP_UPLINK_LORA_TO_GATEWAY 2
#if APP_ROLE == APP_ROLE_SENSOR_NODE
#ifndef APP_UPLINK
#define APP_UPLINK APP_UPLINK_MQTT_DIRECT
#endif
#define APP_HAS_SENSORS 1
#if APP_UPLINK == APP_UPLINK_LORA_TO_GATEWAY
#define APP_HAS_LORA 1
#define APP_HAS_IP_UPLINK 0
#elif APP_UPLINK == APP_UPLINK_MQTT_DIRECT
#define APP_HAS_LORA 0
#define APP_HAS_IP_UPLINK 1
#else
#error "APP_UPLINK must be APP_UPLINK_MQTT_DIRECT or APP_UPLINK_LORA_TO_GATEWAY"
#endif
#elif APP_ROLE == APP_ROLE_LORA_GATEWAY
#undef APP_UPLINK
#define APP_UPLINK APP_UPLINK_MQTT_DIRECT
#define APP_HAS_SENSORS 0
#define APP_HAS_LORA 1
#define APP_HAS_IP_UPLINK 1
#else
#error "APP_ROLE must be APP_ROLE_SENSOR_NODE or APP_ROLE_LORA_GATEWAY"
#endif

/* ===================== IP modem (Arduino USE_ESP8266 / USE_SIM800) ===================== */
// One modem on USART6 (PA11 TX, PA12 RX): ESP8266 ESP-AT (PB7 EN, PB8 RST,
// 115200) or SIM800L (PB0 RST open drain, 9600, GPRS APN kApn/kNetworkUser/
// kNetworkPassword). Used by the gateway and by a direct-MQTT sensor node.
#if !defined(USE_SIM800) && !defined(USE_ESP8266)
#define USE_ESP8266
#endif
#if defined(USE_SIM800) && defined(USE_ESP8266)
#error "Select only one IP modem: USE_SIM800 or USE_ESP8266, not both"
#endif
#ifndef APP_NETWORK_RETRIES_PER_STAGE
#define APP_NETWORK_RETRIES_PER_STAGE 10U
#endif
#if APP_NETWORK_RETRIES_PER_STAGE < 1U || APP_NETWORK_RETRIES_PER_STAGE > 100U
#error "APP_NETWORK_RETRIES_PER_STAGE must be within 1..100"
#endif
/* ===================== Hardware watchdog (Arduino AppConfig.h 800-840) ===================== */
#ifndef APP_ENABLE_HARDWARE_WATCHDOG
#define APP_ENABLE_HARDWARE_WATCHDOG 1
#endif
#ifndef APP_WATCHDOG_TIMEOUT_US
#define APP_WATCHDOG_TIMEOUT_US 30000000UL
#endif
// Controlled fault injection. Leave DISABLED in every production image.
#define APP_WATCHDOG_SELF_TEST_DISABLED 0
#define APP_WATCHDOG_SELF_TEST_AFTER_SETUP 1
#define APP_WATCHDOG_SELF_TEST_MAIN_LOOP 2
#ifndef APP_WATCHDOG_SELF_TEST_MODE
#define APP_WATCHDOG_SELF_TEST_MODE APP_WATCHDOG_SELF_TEST_DISABLED
#endif
#if APP_WATCHDOG_TIMEOUT_US < 1000000UL || APP_WATCHDOG_TIMEOUT_US > 32000000UL
#error "APP_WATCHDOG_TIMEOUT_US must be 1..32 s (IWDG with the ~32 kHz LSI)"
#endif

/* ===================== Battery monitor (Arduino AppConfig.h 642-672) ===================== */
// ADC1_IN0 on PA0; override the divider/reference/calibration at build time.
#ifndef APP_ENABLE_BATTERY_MONITOR
#define APP_ENABLE_BATTERY_MONITOR 1
#endif
#ifndef APP_BATTERY_DIVIDER_HIGH_OHMS
#define APP_BATTERY_DIVIDER_HIGH_OHMS 21600.0f
#endif
#ifndef APP_BATTERY_DIVIDER_LOW_OHMS
#define APP_BATTERY_DIVIDER_LOW_OHMS 9800.0f
#endif
#ifndef APP_BATTERY_ADC_REFERENCE_VOLTS
#define APP_BATTERY_ADC_REFERENCE_VOLTS 3.3f
#endif
#ifndef APP_BATTERY_CALIBRATION_FACTOR
#define APP_BATTERY_CALIBRATION_FACTOR 1.0f
#endif

/* ===================== LoRa options ===================== */
#ifndef APP_LORA_NETWORK_ID
#define APP_LORA_NETWORK_ID 0x4547 // "EG"
#endif
#ifndef APP_LORA_MODULE_SUPPORTS_AS32_V3_RSSI
#define APP_LORA_MODULE_SUPPORTS_AS32_V3_RSSI 0
#endif
// 0: Nodes send scheduled reports without waiting for gateway grants.
// 1: The gateway grants turns to nodes listed in APP_LORA_COORDINATED_NODES.
// Set the same value on the gateway and every node on this LoRa channel
// (Arduino and STM32CubeIDE boards alike).
#ifndef APP_LORA_COORDINATED
#define APP_LORA_COORDINATED 1
#endif
#if APP_LORA_COORDINATED != 0 && APP_LORA_COORDINATED != 1
#error "APP_LORA_COORDINATED must be 0 or 1"
#endif
#ifndef APP_LORA_COORDINATED_NODES
#define APP_LORA_COORDINATED_NODES 1, 2, 3
#endif
#ifndef APP_LORA_GRANT_POLL_MS
#define APP_LORA_GRANT_POLL_MS 30000UL
#endif
// One CRC-protected WIOT frame for node uplinks that fit the radio FIFO.
// Flash the gateway first. Set to 0 on nodes that require the legacy framing.
#ifndef APP_LORA_SINGLE_FRAME_UPLINK
#define APP_LORA_SINGLE_FRAME_UPLINK 1
#endif
#if APP_LORA_SINGLE_FRAME_UPLINK != 0 && APP_LORA_SINGLE_FRAME_UPLINK != 1
#error "APP_LORA_SINGLE_FRAME_UPLINK must be 0 or 1"
#endif

/* ===================== Gateway heartbeat (Arduino AppConfig.h) ===================== */
// Gateway life indication is independent of incoming node traffic and debug.
// Give gateways in the same company/region distinct IDs.
#ifndef APP_ENABLE_GATEWAY_HEARTBEAT
#define APP_ENABLE_GATEWAY_HEARTBEAT true
#endif
#ifndef APP_GATEWAY_ID
#define APP_GATEWAY_ID 1
#endif
#ifndef APP_GATEWAY_HEARTBEAT_SECONDS
#define APP_GATEWAY_HEARTBEAT_SECONDS 60UL
#endif
#if APP_ENABLE_GATEWAY_HEARTBEAT != 0 && APP_ENABLE_GATEWAY_HEARTBEAT != 1
#error "APP_ENABLE_GATEWAY_HEARTBEAT must be true or false"
#endif
#if APP_GATEWAY_ID < 1 || APP_GATEWAY_ID > 65535
#error "APP_GATEWAY_ID must be within 1..65535"
#endif
#if APP_GATEWAY_HEARTBEAT_SECONDS < 10 || APP_GATEWAY_HEARTBEAT_SECONDS > 86400
#error "APP_GATEWAY_HEARTBEAT_SECONDS must be within 10..86400"
#endif

#ifndef APP_ENABLE_WIFI_CREDENTIAL_STORE
#define APP_ENABLE_WIFI_CREDENTIAL_STORE true
#endif

/* ===================== Identity (same macros as the Arduino) ===================== */
#ifndef APP_MQTT_COMPANY
#define APP_MQTT_COMPANY "Company_1"
#endif
#ifndef APP_MQTT_REGION
#define APP_MQTT_REGION "Region_1"
#endif
#define APP_MQTT_STRINGIFY_INNER(value) #value
#define APP_MQTT_STRINGIFY(value) APP_MQTT_STRINGIFY_INNER(value)
#define APP_MQTT_PREFIX "wiot/" APP_MQTT_COMPANY "/" APP_MQTT_REGION
#ifndef APP_NODE_ID
#define APP_NODE_ID 2
#endif
#ifndef APP_SENSOR_ID
#define APP_SENSOR_ID 1
#endif
static_assert(MqttTopicRouting::validSegment(APP_MQTT_COMPANY) &&
              MqttTopicRouting::validSegment(APP_MQTT_REGION),
              "MQTT identity must use ASCII letters, digits, _ or -");
static_assert(sizeof(APP_MQTT_COMPANY) <= 25 && sizeof(APP_MQTT_REGION) <= 25,
              "MQTT company/region must each fit 24 characters");
static_assert(MqttTopicRouting::validNodeLiteral(APP_MQTT_STRINGIFY(APP_NODE_ID)),
              "APP_NODE_ID must be decimal 1..65535 without leading zeros or suffixes");

/* ===================== RS485 sensors (same defaults as the Arduino) ===================== */
#ifndef APP_ENABLE_TUF_SENSOR
#define APP_ENABLE_TUF_SENSOR true
#endif
#ifndef APP_ENABLE_HNDA_SENSOR
#define APP_ENABLE_HNDA_SENSOR false
#endif
#ifndef APP_ENABLE_SONDAS_SENSOR
#define APP_ENABLE_SONDAS_SENSOR false
#endif
// Supmea SUP-FMC240 electromagnetic meter (cumulative totalizer; the node
// derives day/month/year consumption from the trusted RTC).
#ifndef APP_ENABLE_SUPMEA_SENSOR
#define APP_ENABLE_SUPMEA_SENSOR false
#endif
// Addresses programmed in the physical meters (not commands to change them).
#ifndef APP_TUF_SENSOR_MODBUS_ADDRESS
#define APP_TUF_SENSOR_MODBUS_ADDRESS 1
#endif
#ifndef APP_HNDA_SENSOR_MODBUS_ADDRESS
#define APP_HNDA_SENSOR_MODBUS_ADDRESS 3
#endif
#ifndef APP_SONDAS_SENSOR_MODBUS_ADDRESS
#define APP_SONDAS_SENSOR_MODBUS_ADDRESS 4
#endif
#ifndef APP_SUPMEA_SENSOR_MODBUS_ADDRESS
#define APP_SUPMEA_SENSOR_MODBUS_ADDRESS 2
#endif
// Match the meter or simulator. Codes 0-5 are L/h, L/min, L/s, m3/h, m3/min, m3/s.
// Codes 6-11 are mass flow. Cumulative volume is still available in those modes.
#ifndef APP_SUPMEA_FLOW_UNIT_CODE
#define APP_SUPMEA_FLOW_UNIT_CODE 3
#endif
static_assert(APP_SUPMEA_FLOW_UNIT_CODE >= 0 && APP_SUPMEA_FLOW_UNIT_CODE <= 11,
    "APP_SUPMEA_FLOW_UNIT_CODE must be between 0 and 11");
#if APP_TUF_SENSOR_MODBUS_ADDRESS < 1 || APP_TUF_SENSOR_MODBUS_ADDRESS > 247 || \
    APP_HNDA_SENSOR_MODBUS_ADDRESS < 1 || APP_HNDA_SENSOR_MODBUS_ADDRESS > 247 || \
    APP_SONDAS_SENSOR_MODBUS_ADDRESS < 1 || APP_SONDAS_SENSOR_MODBUS_ADDRESS > 247 || \
    APP_SUPMEA_SENSOR_MODBUS_ADDRESS < 1 || APP_SUPMEA_SENSOR_MODBUS_ADDRESS > 247
#error "Every Modbus address must be in the unicast range 1..247"
#endif

/* ===================== Supmea calendar consumption (Arduino AppConfig.h) ===================== */
// The RTC stays UTC; this policy is used only to derive day/month/year keys.
#define APP_CALENDAR_TIMEZONE_UTC 0
#define APP_CALENDAR_TIMEZONE_FIXED_OFFSET 1
#define APP_CALENDAR_TIMEZONE_AFRICA_CAIRO 2
#ifndef APP_CALENDAR_TIMEZONE
#define APP_CALENDAR_TIMEZONE APP_CALENDAR_TIMEZONE_AFRICA_CAIRO
#endif
#if APP_CALENDAR_TIMEZONE != APP_CALENDAR_TIMEZONE_UTC && \
    APP_CALENDAR_TIMEZONE != APP_CALENDAR_TIMEZONE_FIXED_OFFSET && \
    APP_CALENDAR_TIMEZONE != APP_CALENDAR_TIMEZONE_AFRICA_CAIRO
#error "APP_CALENDAR_TIMEZONE must be UTC, FIXED_OFFSET, or AFRICA_CAIRO"
#endif
#ifndef APP_CALENDAR_FIXED_UTC_OFFSET_MINUTES
#define APP_CALENDAR_FIXED_UTC_OFFSET_MINUTES 120
#endif
#ifndef APP_SUPMEA_COUNTER_NOISE_LITERS
#define APP_SUPMEA_COUNTER_NOISE_LITERS 2ULL
#endif
#ifndef APP_SUPMEA_MAX_EXPECTED_FLOW_M3H
// Zero disables physical jump rejection until the installed pipe/meter range
// is known; commissioning must set the real limit.
#define APP_SUPMEA_MAX_EXPECTED_FLOW_M3H 0.0f
#endif
#ifndef APP_SUPMEA_MAX_FLOW_SAFETY_FACTOR
#define APP_SUPMEA_MAX_FLOW_SAFETY_FACTOR 1.5f
#endif
#ifndef APP_FLOW_FLASH_CHECKPOINT_SECONDS
#define APP_FLOW_FLASH_CHECKPOINT_SECONDS 86400UL
#endif
#ifndef APP_RESET_SUPMEA_PERIOD_STATE
#define APP_RESET_SUPMEA_PERIOD_STATE 0
#endif

/* ===================== SPI-flash journal (Arduino AppConfig.h 153-182) ===================== */
// S25FL064L on SPI1: one committed snapshot per completed sensor cycle, stored
// Status, LAST/TODAY history download with server ACKs, CLEAR/CANCEL/STATUS.
#ifndef APP_ENABLE_SPI_FLASH
#define APP_ENABLE_SPI_FLASH true
#endif
#ifndef APP_FLASH_SPI_HZ
#define APP_FLASH_SPI_HZ 4000000UL
#endif
#if APP_FLASH_SPI_HZ < 100000UL || APP_FLASH_SPI_HZ > 12000000UL
#error "APP_FLASH_SPI_HZ must be 100000..12000000"
#endif
#ifndef APP_FLASH_RETENTION_SECONDS
// Elapsed seconds per journal generation; 0 = manual CLEAR_FLASH only.
#define APP_FLASH_RETENTION_SECONDS 86400UL
#endif
#ifndef APP_FLASH_HISTORY_ACK_TIMEOUT_MS
#define APP_FLASH_HISTORY_ACK_TIMEOUT_MS 60000UL
#endif
#ifndef APP_FLASH_HISTORY_MAX_ATTEMPTS
#define APP_FLASH_HISTORY_MAX_ATTEMPTS 3U
#endif
#if APP_ENABLE_SPI_FLASH != 0 && APP_ENABLE_SPI_FLASH != 1
#error "APP_ENABLE_SPI_FLASH must be true or false"
#endif
#if APP_FLASH_HISTORY_ACK_TIMEOUT_MS < 10000UL || APP_FLASH_HISTORY_ACK_TIMEOUT_MS > 300000UL
#error "APP_FLASH_HISTORY_ACK_TIMEOUT_MS must be 10000..300000"
#endif
#if APP_FLASH_HISTORY_MAX_ATTEMPTS < 1 || APP_FLASH_HISTORY_MAX_ATTEMPTS > 5
#error "APP_FLASH_HISTORY_MAX_ATTEMPTS must be 1..5"
#endif

/* ===================== Power modes (Arduino AppConfig.h 60-150, 241-345) =====================
 * NORMAL: always awake (default). POWER_DOWN (RTC_PERIODIC) and QUEUED: sample,
 * report, listen, then STM32 Standby until the RTC alarm. REMOTE_WAKE: CPU Sleep
 * between SRATE/STRAN work, WAKE command leases. LORA_WOR: STM32 Stop with the
 * E32 in Mode 2; a gateway built with APP_LORA_GATEWAY_WOR_TX wakes it. */
#define APP_COMPONENT_MODE_NORMAL 0
#define APP_COMPONENT_MODE_POWER_DOWN 1
#define APP_COMPONENT_MODE_WAKE_ON_RADIO 2
#define APP_COMPONENT_MODE_LORA_WOR 3
#define APP_COMPONENT_MODE_QUEUED 4
#define APP_COMPONENT_MODE_REMOTE_WAKE 2
#ifndef APP_CONTROLLER_POWER_MODE
#define APP_CONTROLLER_POWER_MODE APP_COMPONENT_MODE_NORMAL
#endif
#ifndef APP_LORA_POWER_MODE
#define APP_LORA_POWER_MODE APP_COMPONENT_MODE_NORMAL
#endif
#ifndef APP_WIFI_POWER_MODE
#define APP_WIFI_POWER_MODE APP_COMPONENT_MODE_NORMAL
#endif
#ifndef APP_SIM_POWER_MODE
#define APP_SIM_POWER_MODE APP_COMPONENT_MODE_NORMAL
#endif
#ifndef APP_POWER_SLEEP_SECONDS
#define APP_POWER_SLEEP_SECONDS 20UL
#endif
#ifndef APP_POWER_COMMAND_WINDOW_MS
#define APP_POWER_COMMAND_WINDOW_MS 5000UL
#endif
#ifndef APP_POWER_SLEEP_ENTRY_TIMEOUT_MS
#define APP_POWER_SLEEP_ENTRY_TIMEOUT_MS 1000UL
#endif
#ifndef APP_QUEUED_COMMAND_WINDOW_MS
#define APP_QUEUED_COMMAND_WINDOW_MS 20000UL
#endif
#ifndef APP_LORA_WOR_WATCHDOG_WAKE_SECONDS
#define APP_LORA_WOR_WATCHDOG_WAKE_SECONDS 15UL
#endif
#ifndef APP_LORA_WOR_COMMAND_WINDOW_MS
#define APP_LORA_WOR_COMMAND_WINDOW_MS 5000UL
#endif
#ifndef APP_LORA_WOR_USE_APP_SCHEDULE
#define APP_LORA_WOR_USE_APP_SCHEDULE true
#endif
#define APP_LORA_WOR_WAKE_SOURCE_AUX 0
#define APP_LORA_WOR_WAKE_SOURCE_UART_RX 1
#ifndef APP_LORA_WOR_WAKE_SOURCE
#define APP_LORA_WOR_WAKE_SOURCE APP_LORA_WOR_WAKE_SOURCE_UART_RX
#endif
#ifndef APP_LORA_GATEWAY_WOR_TX
#define APP_LORA_GATEWAY_WOR_TX 1
#endif
#ifndef APP_REMOTE_WAKE_USE_APP_SCHEDULE
#define APP_REMOTE_WAKE_USE_APP_SCHEDULE true
#endif
#ifndef APP_REMOTE_WAKE_DEFAULT_SECONDS
#define APP_REMOTE_WAKE_DEFAULT_SECONDS 60UL
#endif
#ifndef APP_REMOTE_WAKE_POLL_INTERVAL_MS
#define APP_REMOTE_WAKE_POLL_INTERVAL_MS 100UL
#endif
#if (APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_NORMAL && \
     APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_POWER_DOWN && \
     APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_REMOTE_WAKE && \
     APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_LORA_WOR && \
     APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_QUEUED) || \
    (APP_LORA_POWER_MODE != APP_COMPONENT_MODE_NORMAL && \
     APP_LORA_POWER_MODE != APP_COMPONENT_MODE_POWER_DOWN && \
     APP_LORA_POWER_MODE != APP_COMPONENT_MODE_WAKE_ON_RADIO)
#error "Invalid controller or radio power mode"
#endif
#define APP_CONTROLLER_USES_STANDBY \
    (APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_POWER_DOWN || \
     APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_QUEUED)
#if APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_NORMAL && APP_ROLE == APP_ROLE_LORA_GATEWAY
#error "A gateway must remain NORMAL; low-power application cycles are supported only on a sensor node"
#endif
#if (APP_WIFI_POWER_MODE != APP_COMPONENT_MODE_NORMAL && APP_WIFI_POWER_MODE != APP_COMPONENT_MODE_POWER_DOWN) || \
    (APP_SIM_POWER_MODE != APP_COMPONENT_MODE_NORMAL && APP_SIM_POWER_MODE != APP_COMPONENT_MODE_POWER_DOWN)
#error "Invalid controller or radio power mode"
#endif
#if APP_HAS_LORA && APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_LORA_WOR && \
    APP_LORA_POWER_MODE != APP_COMPONENT_MODE_WAKE_ON_RADIO
#error "LORA_WOR requires APP_LORA_POWER_MODE=APP_COMPONENT_MODE_WAKE_ON_RADIO"
#endif
#if APP_HAS_LORA && APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_LORA_WOR && \
    APP_LORA_POWER_MODE == APP_COMPONENT_MODE_WAKE_ON_RADIO
#error "WAKE_ON_RADIO is supported only by the LORA_WOR controller profile"
#endif
#if APP_HAS_LORA && APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_REMOTE_WAKE && \
    APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_LORA_WOR && \
    ((APP_CONTROLLER_USES_STANDBY && APP_LORA_POWER_MODE != APP_COMPONENT_MODE_POWER_DOWN) || \
     (!APP_CONTROLLER_USES_STANDBY && APP_LORA_POWER_MODE != APP_COMPONENT_MODE_NORMAL))
#error "LoRa NORMAL/Standby profiles require the matching LoRa power policy"
#endif
#if APP_HAS_IP_UPLINK && defined(USE_ESP8266) && \
    APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_REMOTE_WAKE && \
    ((APP_CONTROLLER_USES_STANDBY && APP_WIFI_POWER_MODE != APP_COMPONENT_MODE_POWER_DOWN) || \
     (!APP_CONTROLLER_USES_STANDBY && APP_WIFI_POWER_MODE != APP_COMPONENT_MODE_NORMAL))
#error "ESP8266 NORMAL/Standby profiles require the matching ESP power policy"
#endif
#if APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_LORA_WOR && !APP_HAS_LORA
#error "LORA_WOR requires a LoRa sensor node; direct SIM/WiFi cannot wake this PCB"
#endif
#if APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_REMOTE_WAKE && \
    ((APP_HAS_IP_UPLINK && defined(USE_ESP8266) && APP_WIFI_POWER_MODE != APP_COMPONENT_MODE_NORMAL) || \
     (APP_HAS_IP_UPLINK && defined(USE_SIM800) && APP_SIM_POWER_MODE != APP_COMPONENT_MODE_NORMAL))
#error "REMOTE_WAKE requires the selected radio to remain NORMAL/connected; a deep-sleep radio cannot receive WAKE"
#endif
#if APP_HAS_IP_UPLINK && defined(USE_SIM800) && \
    (APP_CONTROLLER_USES_STANDBY || APP_SIM_POWER_MODE == APP_COMPONENT_MODE_POWER_DOWN)
#error "SIM800L periodic POWER_DOWN is unsafe on this PCB: route MCU-controlled PWRKEY (and preferably DTR/RI) before enabling it; GSM_RST alone cannot power the modem back on"
#endif
#if APP_LORA_GATEWAY_WOR_TX && APP_ROLE != APP_ROLE_LORA_GATEWAY
#error "APP_LORA_GATEWAY_WOR_TX is only valid on a LoRa gateway build"
#endif
#if APP_HAS_LORA && APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_REMOTE_WAKE && \
    APP_LORA_POWER_MODE != APP_COMPONENT_MODE_NORMAL
#error "REMOTE_WAKE requires the selected radio to remain NORMAL/connected; a deep-sleep radio cannot receive WAKE"
#endif
#if APP_POWER_SLEEP_SECONDS < 5UL || APP_POWER_SLEEP_SECONDS > 604800UL
#error "APP_POWER_SLEEP_SECONDS must be between 5 seconds and 7 days"
#endif
#if APP_POWER_COMMAND_WINDOW_MS > 60000UL
#error "APP_POWER_COMMAND_WINDOW_MS must not exceed 60000 milliseconds"
#endif
#if APP_QUEUED_COMMAND_WINDOW_MS < 5000UL || APP_QUEUED_COMMAND_WINDOW_MS > 60000UL
#error "APP_QUEUED_COMMAND_WINDOW_MS must be 5000..60000 milliseconds"
#endif
#if APP_LORA_WOR_COMMAND_WINDOW_MS < 1000UL || APP_LORA_WOR_COMMAND_WINDOW_MS > 60000UL
#error "APP_LORA_WOR_COMMAND_WINDOW_MS must be 1000..60000 milliseconds"
#endif
#if APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_LORA_WOR && APP_ENABLE_HARDWARE_WATCHDOG && \
    APP_WATCHDOG_TIMEOUT_US <= (APP_LORA_WOR_WATCHDOG_WAKE_SECONDS + 2UL) * 1000000UL
#error "LORA_WOR RTC heartbeat must be at least 2 seconds shorter than IWDG timeout"
#endif
#if APP_LORA_WOR_WATCHDOG_WAKE_SECONDS < 2UL || APP_LORA_WOR_WATCHDOG_WAKE_SECONDS > 15UL
#error "APP_LORA_WOR_WATCHDOG_WAKE_SECONDS must be 2..15 seconds"
#endif
#if APP_LORA_WOR_USE_APP_SCHEDULE != 0 && APP_LORA_WOR_USE_APP_SCHEDULE != 1
#error "APP_LORA_WOR_USE_APP_SCHEDULE must be true or false"
#endif
#if APP_LORA_WOR_WAKE_SOURCE != APP_LORA_WOR_WAKE_SOURCE_AUX && \
    APP_LORA_WOR_WAKE_SOURCE != APP_LORA_WOR_WAKE_SOURCE_UART_RX
#error "APP_LORA_WOR_WAKE_SOURCE must be AUX or UART_RX"
#endif
#if APP_POWER_SLEEP_ENTRY_TIMEOUT_MS < 100UL || APP_POWER_SLEEP_ENTRY_TIMEOUT_MS > 5000UL
#error "APP_POWER_SLEEP_ENTRY_TIMEOUT_MS must be between 100 and 5000 milliseconds"
#endif
#if APP_REMOTE_WAKE_USE_APP_SCHEDULE != 0 && APP_REMOTE_WAKE_USE_APP_SCHEDULE != 1
#error "APP_REMOTE_WAKE_USE_APP_SCHEDULE must be true or false"
#endif
#if APP_REMOTE_WAKE_DEFAULT_SECONDS < 1UL || APP_REMOTE_WAKE_DEFAULT_SECONDS > 86400UL
#error "APP_REMOTE_WAKE_DEFAULT_SECONDS must be between 1 and 86400 seconds"
#endif
#if APP_REMOTE_WAKE_POLL_INTERVAL_MS < 10UL || APP_REMOTE_WAKE_POLL_INTERVAL_MS > 1000UL
#error "APP_REMOTE_WAKE_POLL_INTERVAL_MS must be between 10 and 1000 milliseconds"
#endif

/* ===================== Latching valve, TB6612FNG (Arduino AppConfig.h 696-750) =====================
 * STBY = PB12 (HIGH only during a pulse), AIN1 = PB9, AIN2 = PB15, cutoff timer TIM10.
 * VALVE (command 5) drives one bounded pulse; node_status is the commanded state,
 * not position feedback. Set the pulse lengths/polarity from the valve datasheet. */
#ifndef APP_ENABLE_LATCHING_VALVE
#define APP_ENABLE_LATCHING_VALVE true
#endif
#ifndef APP_VALVE_OPEN_PULSE_MS
#define APP_VALVE_OPEN_PULSE_MS 50UL
#endif
#ifndef APP_VALVE_CLOSE_PULSE_MS
#define APP_VALVE_CLOSE_PULSE_MS 50UL
#endif
#ifndef APP_VALVE_POLARITY_CONFIRMED
#define APP_VALVE_POLARITY_CONFIRMED true
#endif
#ifndef APP_VALVE_OPEN_AIN1_HIGH
#define APP_VALVE_OPEN_AIN1_HIGH true
#endif
#ifndef APP_VALVE_MIN_INTERVAL_MS
#define APP_VALVE_MIN_INTERVAL_MS 1000UL
#endif
#if APP_VALVE_OPEN_PULSE_MS < 0 || APP_VALVE_OPEN_PULSE_MS > 1000 || \
    APP_VALVE_CLOSE_PULSE_MS < 0 || APP_VALVE_CLOSE_PULSE_MS > 1000
#error "Valve pulse must be 0 (inhibited) or 1..1000 ms; 1000 is a software ceiling, not a coil rating"
#endif
#if APP_VALVE_MIN_INTERVAL_MS < 1000 || APP_VALVE_MIN_INTERVAL_MS > 60000
#error "APP_VALVE_MIN_INTERVAL_MS must be 1000..60000 ms"
#endif

/* ===================== Command replies ===================== */
// true: action commands return success/rejection Telemetry ACKs (Arduino default).
#ifndef APP_ENABLE_COMMAND_ACK_REPLIES
#define APP_ENABLE_COMMAND_ACK_REPLIES true
#endif

/* ===================== Diagnostics ===================== */
// Arduino AppConfig.h 17-37: APP_ENABLE_DEBUG=false removes all console output
// (protocol UARTs are unaffected); APP_DEBUG_LITE=true keeps only the structured
// APP_LOG_EVENT / APP_LOG_EVENT_WARN / APP_LOG_ERROR lines (platform/DebugLog.hpp).
#ifndef APP_ENABLE_DEBUG
#define APP_ENABLE_DEBUG true
#endif
#ifndef APP_DEBUG_LITE
#define APP_DEBUG_LITE false
#endif
#define APP_DEBUG_FULL_ENABLED (APP_ENABLE_DEBUG && !APP_DEBUG_LITE)
#if APP_DEBUG_LITE != 0 && APP_DEBUG_LITE != 1
#error "APP_DEBUG_LITE must be true or false"
#endif
// Raw LoRa wire hex dumps (Arduino APP_DEBUG_RAW_FRAMES); off by default.
#ifndef APP_DEBUG_RAW_FRAMES
#define APP_DEBUG_RAW_FRAMES false
#endif
// Dump only correlated replies in FULL debug without enabling all raw-frame logs.
#ifndef APP_DEBUG_REPLY_BYTES
#define APP_DEBUG_REPLY_BYTES true
#endif
#if APP_DEBUG_REPLY_BYTES != 0 && APP_DEBUG_REPLY_BYTES != 1
#error "APP_DEBUG_REPLY_BYTES must be true or false"
#endif
// Bench diagnostics for Modbus replies on the debug UART, in either lite or full mode.
#ifndef APP_DEBUG_RS485_RX
#define APP_DEBUG_RS485_RX true
#endif
#if APP_DEBUG_RS485_RX != 0 && APP_DEBUG_RS485_RX != 1
#error "APP_DEBUG_RS485_RX must be true or false"
#endif

namespace AppConfig
{
/* Settings marked "run time" below are variables when APP_ENABLE_SERIAL_CONFIG
 * is on: the build value is the *Default constant, and config/RuntimeConfig.cpp
 * replaces it at boot with the commissioned value (same names as the Arduino). */
constexpr uint16_t kNodeIdDefault = APP_NODE_ID;
#if APP_ENABLE_SERIAL_CONFIG
extern uint16_t kNodeId;                       // run time
#else
constexpr uint16_t kNodeId = kNodeIdDefault;
#endif
constexpr uint16_t kGatewayNodeId = 0U;
constexpr uint16_t kSensorId = APP_SENSOR_ID;
static_assert(APP_LORA_NETWORK_ID > 0 && APP_LORA_NETWORK_ID <= 65535, "LoRa network ID must be 1..65535");
constexpr uint16_t kLoraNetworkIdDefault = APP_LORA_NETWORK_ID;
#if APP_ENABLE_SERIAL_CONFIG
extern uint16_t kLoraNetworkId;                // run time
#else
constexpr uint16_t kLoraNetworkId = kLoraNetworkIdDefault;
#endif

extern const Platform::GpioPin kLoraMd0Pin;
extern const Platform::GpioPin kLoraMd1Pin;
extern const Platform::GpioPin kLoraAuxPin;
extern const Platform::GpioPin kRs485DirectionPin;
extern const Platform::GpioPin kEspEnablePin;   // PB7 -> ESP_EN (active high)
extern const Platform::GpioPin kEspResetPin;    // PB8 -> ESP_RST (active low)
constexpr uint32_t kEspResetPulseMs = 100UL;
constexpr uint32_t kEspBootDelayMs = 3000UL;
extern const Platform::GpioPin kSimResetPin;    // PB0 -> SIM800L RESET (open drain)
constexpr uint32_t kSimResetPulseMs = 250UL;     // Arduino AppConfig.h
constexpr uint32_t kSimBootDelayMs = 3000UL;
#if defined(USE_SIM800)
constexpr uint32_t kModemBaud = 9600UL;
#else
constexpr uint32_t kModemBaud = 115200UL;
#endif
constexpr uint8_t kNetworkRetriesPerStage = APP_NETWORK_RETRIES_PER_STAGE;
constexpr bool kEnableWifiCredentialStore = APP_ENABLE_WIFI_CREDENTIAL_STORE;
constexpr uint32_t kWifiCredentialEepromAddress = 0U; // Arduino EEPROM map 0..111

// Sensor enables and Modbus addresses use the Arduino names (run time).
constexpr bool kEnableTufSensorDefault = APP_HAS_SENSORS && APP_ENABLE_TUF_SENSOR;
constexpr bool kEnableSupmeaSensorDefault = APP_HAS_SENSORS && APP_ENABLE_SUPMEA_SENSOR;
constexpr bool kEnableHndaSensorDefault = APP_HAS_SENSORS && APP_ENABLE_HNDA_SENSOR;
constexpr bool kEnableSondasSensorDefault = APP_HAS_SENSORS && APP_ENABLE_SONDAS_SENSOR;
constexpr uint8_t kTufModbusAddressDefault = APP_TUF_SENSOR_MODBUS_ADDRESS;
constexpr uint8_t kSupmeaSensorModbusAddressDefault = APP_SUPMEA_SENSOR_MODBUS_ADDRESS;
constexpr uint8_t kHndaModbusAddressDefault = APP_HNDA_SENSOR_MODBUS_ADDRESS;
constexpr uint8_t kSondasModbusAddressDefault = APP_SONDAS_SENSOR_MODBUS_ADDRESS;
constexpr uint16_t kSupmeaFlowUnitCode = APP_SUPMEA_FLOW_UNIT_CODE;
#if APP_ENABLE_SERIAL_CONFIG
extern bool kEnableTufSensor;
extern bool kEnableSupmeaSensor;
extern bool kEnableHndaSensor;
extern bool kEnableSondasSensor;
extern uint8_t kTufModbusAddress;
extern uint8_t kSupmeaSensorModbusAddress;
extern uint8_t kHndaModbusAddress;
extern uint8_t kSondasModbusAddress;
#else
constexpr bool kEnableTufSensor = kEnableTufSensorDefault;
constexpr bool kEnableSupmeaSensor = kEnableSupmeaSensorDefault;
constexpr bool kEnableHndaSensor = kEnableHndaSensorDefault;
constexpr bool kEnableSondasSensor = kEnableSondasSensorDefault;
constexpr uint8_t kTufModbusAddress = kTufModbusAddressDefault;
constexpr uint8_t kSupmeaSensorModbusAddress = kSupmeaSensorModbusAddressDefault;
constexpr uint8_t kHndaModbusAddress = kHndaModbusAddressDefault;
constexpr uint8_t kSondasModbusAddress = kSondasModbusAddressDefault;
#endif
constexpr bool kEnableBatteryMonitor = APP_HAS_SENSORS && (APP_ENABLE_BATTERY_MONITOR != 0);

constexpr uint16_t kSensorMaskFlowMeter = 0x0001U;                 // TUF
constexpr uint16_t kSensorMaskSoilMoistureTemperature = 0x0002U;   // HNDA
constexpr uint16_t kSensorMaskSoilMoistureTemperatureEc = 0x0004U; // Sondas
constexpr uint16_t kSensorMaskSupmea = 0x0008U;
static_assert(!(kEnableSupmeaSensorDefault && kEnableTufSensorDefault &&
                kSupmeaSensorModbusAddressDefault == kTufModbusAddressDefault),
              "TUF and Supmea must use different Modbus addresses");
static_assert(!(kEnableSupmeaSensorDefault && kEnableHndaSensorDefault &&
                kSupmeaSensorModbusAddressDefault == kHndaModbusAddressDefault),
              "Supmea and HNDA must use different Modbus addresses");
static_assert(!(kEnableSupmeaSensorDefault && kEnableSondasSensorDefault &&
                kSupmeaSensorModbusAddressDefault == kSondasModbusAddressDefault),
              "Supmea and Sondas must use different Modbus addresses");

constexpr uint8_t kCalendarTimezone = APP_CALENDAR_TIMEZONE;
constexpr int16_t kCalendarFixedUtcOffsetMinutes = APP_CALENDAR_FIXED_UTC_OFFSET_MINUTES;
constexpr uint64_t kSupmeaCounterNoiseLiters = APP_SUPMEA_COUNTER_NOISE_LITERS;
constexpr float kSupmeaMaxExpectedFlowM3h = APP_SUPMEA_MAX_EXPECTED_FLOW_M3H;
constexpr float kSupmeaMaxFlowSafetyFactor = APP_SUPMEA_MAX_FLOW_SAFETY_FACTOR;
constexpr uint32_t kFlowFlashCheckpointSeconds = APP_FLOW_FLASH_CHECKPOINT_SECONDS;
constexpr bool kResetSupmeaPeriodState = APP_RESET_SUPMEA_PERIOD_STATE != 0;
constexpr int kFlowAccumulatorEepromAddress = 128; // Arduino EEPROM map 128..183
constexpr uint32_t kWatchdogCounterEepromAddress = 192U; // 192..211
constexpr uint32_t kValveEepromAddress = 212U;           // 212..231
constexpr uint32_t kPowerCounterEepromAddress = 232U;    // 232..251

static_assert(APP_ENABLE_LATCHING_VALVE == true || APP_ENABLE_LATCHING_VALVE == false,
              "APP_ENABLE_LATCHING_VALVE must be true or false");
static_assert(APP_VALVE_POLARITY_CONFIRMED == true || APP_VALVE_POLARITY_CONFIRMED == false,
              "APP_VALVE_POLARITY_CONFIRMED must be true or false");
static_assert(APP_VALVE_OPEN_AIN1_HIGH == true || APP_VALVE_OPEN_AIN1_HIGH == false,
              "APP_VALVE_OPEN_AIN1_HIGH must be true or false");
/* Arduino pin identifiers (port << 4 | pin), see platform/ArduinoCompat.hpp. */
constexpr uint32_t kValveAin1Pin = (1U << 4) | 9U;       // PB9
constexpr uint32_t kValveAin2Pin = (1U << 4) | 15U;      // PB15
constexpr uint32_t kOpenCloseNodeGpio = (1U << 4) | 12U; // PB12, TB6612FNG STBY
constexpr uint32_t kValveOpenPulseMs = APP_VALVE_OPEN_PULSE_MS;
constexpr uint32_t kValveClosePulseMs = APP_VALVE_CLOSE_PULSE_MS;
constexpr uint32_t kValveMinIntervalMs = APP_VALVE_MIN_INTERVAL_MS;
constexpr bool kValvePolarityConfirmed = APP_VALVE_POLARITY_CONFIRMED;
constexpr bool kValveOpenAin1High = APP_VALVE_OPEN_AIN1_HIGH;
constexpr bool kOpenCloseNodeActiveLow = false;
constexpr bool kOpenCloseNodeGpioConflictsWithLora = false; // STBY PB12, LoRa AUX PC13
constexpr bool kEnableOpenCloseNodeOutput = APP_HAS_SENSORS && APP_ENABLE_LATCHING_VALVE &&
                                            !kOpenCloseNodeGpioConflictsWithLora;
static_assert(kValveAin1Pin != kValveAin2Pin && kValveAin1Pin != kOpenCloseNodeGpio &&
              kValveAin2Pin != kOpenCloseNodeGpio, "TB6612FNG pins must be distinct");

constexpr bool kEnableSpiFlash = APP_ENABLE_SPI_FLASH;

constexpr bool kPowerDownEnabled = APP_CONTROLLER_POWER_MODE != APP_COMPONENT_MODE_NORMAL;
constexpr bool kRemoteWakeEnabled = APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_REMOTE_WAKE;
constexpr bool kControllerPowerDown = APP_CONTROLLER_USES_STANDBY;
constexpr bool kQueuedCommands = APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_QUEUED;
constexpr bool kLoraWakeOnRadio = APP_CONTROLLER_POWER_MODE == APP_COMPONENT_MODE_LORA_WOR;
constexpr bool kLoraPowerDown = APP_LORA_POWER_MODE == APP_COMPONENT_MODE_POWER_DOWN;
constexpr bool kWifiPowerDown = APP_WIFI_POWER_MODE == APP_COMPONENT_MODE_POWER_DOWN;
constexpr bool kSimPowerDown = APP_SIM_POWER_MODE == APP_COMPONENT_MODE_POWER_DOWN;
constexpr uint32_t kPowerSleepSeconds = APP_POWER_SLEEP_SECONDS;
constexpr uint32_t kPowerCommandWindowMs = APP_POWER_COMMAND_WINDOW_MS;
constexpr uint32_t kQueuedCommandWindowMs = APP_QUEUED_COMMAND_WINDOW_MS;
constexpr uint32_t kLoraWorCommandWindowMs = APP_LORA_WOR_COMMAND_WINDOW_MS;
constexpr uint32_t kLoraWorWatchdogWakeSeconds = APP_LORA_WOR_WATCHDOG_WAKE_SECONDS;
constexpr uint32_t kPowerSleepEntryTimeoutMs = APP_POWER_SLEEP_ENTRY_TIMEOUT_MS;
constexpr uint32_t kPowerMaximumSleepSeconds = 604800UL;
constexpr uint32_t kRemoteWakeDefaultSeconds = APP_REMOTE_WAKE_DEFAULT_SECONDS;
constexpr uint32_t kRemoteWakeMaximumSeconds = 86400UL;
constexpr uint32_t kRemoteWakePollIntervalMs = APP_REMOTE_WAKE_POLL_INTERVAL_MS;
constexpr bool kRemoteWakeUsesAppSchedule = APP_REMOTE_WAKE_USE_APP_SCHEDULE;
constexpr uint32_t kFlashExpectedJedec = 0x016017UL;          // S25FL064L
constexpr uint32_t kFlashCapacityBytes = 8UL * 1024UL * 1024UL;
constexpr uint32_t kFlashRetentionSeconds = APP_FLASH_RETENTION_SECONDS;
constexpr uint32_t kFlashHistoryAckTimeoutMs = APP_FLASH_HISTORY_ACK_TIMEOUT_MS;
constexpr uint8_t kFlashHistoryMaxAttempts = APP_FLASH_HISTORY_MAX_ATTEMPTS;
static_assert(kCalendarFixedUtcOffsetMinutes >= -720 && kCalendarFixedUtcOffsetMinutes <= 840,
              "Calendar UTC offset must be between -12:00 and +14:00");
static_assert(kSupmeaMaxExpectedFlowM3h >= 0.0f, "Supmea maximum expected flow cannot be negative");
static_assert(kSupmeaMaxFlowSafetyFactor >= 1.0f, "Supmea maximum-flow safety factor must be at least 1.0");
static_assert(!(kEnableTufSensorDefault && kEnableHndaSensorDefault &&
                kTufModbusAddressDefault == kHndaModbusAddressDefault),
              "TUF and HNDA must use different Modbus addresses");
static_assert(!(kEnableTufSensorDefault && kEnableSondasSensorDefault &&
                kTufModbusAddressDefault == kSondasModbusAddressDefault),
              "TUF and Sondas must use different Modbus addresses");
static_assert(!(kEnableHndaSensorDefault && kEnableSondasSensorDefault &&
                kHndaModbusAddressDefault == kSondasModbusAddressDefault),
              "HNDA and Sondas must use different Modbus addresses");

constexpr uint16_t kSoilMoistureTemperatureTemperatureRegister = 0x0000U;
constexpr uint16_t kSoilMoistureTemperatureMoistureRegister = 0x0001U;
constexpr float kSoilMoistureTemperatureScale = 10.0F;
constexpr uint16_t kSoilMoistureTemperatureEcTemperatureRegister = 0x0000U;
constexpr uint16_t kSoilMoistureTemperatureEcMoistureRegister = 0x0001U;
constexpr uint16_t kSoilMoistureTemperatureEcRegister = 0x0002U;
constexpr float kSoilMoistureTemperatureEcTemperatureScale = 10.0F;
constexpr float kSoilMoistureTemperatureEcMoistureScale = 10.0F;
constexpr float kSoilMoistureTemperatureEcScale = 1.0F;

// Modbus timing taken from the tested Arduino build (ModbusMaster + TufSensor).
constexpr uint32_t kModbusResponseTimeoutMs = 2000UL;
constexpr uint32_t kRs485BaudRate = 9600UL; // USART1 on the sensor node (main.cpp), 8N1
constexpr uint32_t kTufInterRequestDelayMs = 100UL;

constexpr uint8_t kBatterySampleCount = 16U;
constexpr uint16_t kBatteryAdcMaximumCount = 4095U;
constexpr float kBatteryDividerHighOhms = APP_BATTERY_DIVIDER_HIGH_OHMS;
constexpr float kBatteryDividerLowOhms = APP_BATTERY_DIVIDER_LOW_OHMS;
constexpr float kBatteryAdcReferenceVolts = APP_BATTERY_ADC_REFERENCE_VOLTS;
constexpr float kBatteryCalibrationFactor = APP_BATTERY_CALIBRATION_FACTOR;

constexpr bool kEnableHardwareWatchdog = APP_ENABLE_HARDWARE_WATCHDOG != 0;
constexpr uint32_t kWatchdogTimeoutUs = APP_WATCHDOG_TIMEOUT_US;
constexpr uint32_t kWatchdogForcedResetTimeoutUs = 250000UL;
constexpr uint8_t kWatchdogSelfTestMode = APP_WATCHDOG_SELF_TEST_MODE;
constexpr uint32_t kFlashSpiHz = APP_FLASH_SPI_HZ;

constexpr size_t kAesBlockSize = 16U;
constexpr size_t kIvLength = 16U;
// Same logical capacity as the Arduino (largest encrypted Telemetry is 577 B).
constexpr size_t kCodecBufferSize = 640U;
constexpr uint8_t kProtocolVersion = 1U;
constexpr uint32_t kDefaultSamplingPeriodMs = 10000UL;
constexpr uint32_t kDefaultTransmissionPeriodMs = 15000UL;
constexpr uint32_t kDefaultRtcEpoch = 1704067200UL;
constexpr uint32_t kMinimumRateSeconds = 10UL;
constexpr uint32_t kMaximumRateSeconds = 86400UL;           // matches the server limit
constexpr uint32_t kMinimumValidRtcEpoch = 1704067200UL;    // 2024-01-01 UTC
constexpr uint32_t kPowerMinimumValidRtcEpoch = kMinimumValidRtcEpoch; // Arduino name
constexpr uint32_t kFirstUnsupportedRtcEpoch = 4102444800UL; // 2100-01-01 UTC
constexpr bool kEnableCommandAckRepliesDefault = APP_ENABLE_COMMAND_ACK_REPLIES;
#if APP_ENABLE_SERIAL_CONFIG
extern bool kEnableCommandAckReplies;          // run time
#else
constexpr bool kEnableCommandAckReplies = kEnableCommandAckRepliesDefault;
#endif

constexpr uint16_t kMqttPortDefault = APP_GATEWAY_MQTT_TLS ? 8883U : 1883U;
#if APP_ENABLE_SERIAL_CONFIG
extern uint16_t kMqttPort;                     // run time
#else
constexpr uint16_t kMqttPort = kMqttPortDefault;
#endif
constexpr uint16_t kMqttKeepAliveSeconds = 45U;
constexpr uint32_t kMqttReconnectIntervalMs = 3000UL;
constexpr bool kEnableGatewayHeartbeatLogs = APP_DEBUG_FULL_ENABLED; // Arduino AppConfig.h
constexpr bool kEnableVerboseMqttLogs = APP_DEBUG_FULL_ENABLED;

constexpr bool kLoraModuleSupportsRssi = APP_LORA_MODULE_SUPPORTS_AS32_V3_RSSI != 0;
constexpr bool kEnableAs32RssiDiagnostics = kLoraModuleSupportsRssi;
constexpr uint32_t kLoraDiagnosticsPeriodMs = 5000UL;
constexpr bool kEnableLoraFrameHexLogs = APP_DEBUG_RAW_FRAMES;
constexpr bool kEnableLoraErrorHexLogs = APP_DEBUG_RAW_FRAMES;
// The UART radio may packetize an extended frame internally. Keep it below
// the AS32 256-byte FIFO. Other frames use the original short wire format.
constexpr size_t kLoraSingleUplinkMaxWireBytes = 240U;
constexpr size_t kLoraMaxWireFrameBytes = 48U;
constexpr uint32_t kLoraAuxBusyDetectTimeoutMs = 200UL;
constexpr uint32_t kLoraInterPacketGuardMs = 500UL;
constexpr uint32_t kLoraFinalPacketGuardMs = 200UL;
constexpr uint32_t kLoraFragmentAckTimeoutMs = 12000UL;
// In coordinated mode the gateway is idle on the radio while it waits for the
// granted node, so the ACK arrives quickly and a shorter wait is enough.
constexpr uint32_t kLoraCoordinatedAckTimeoutMs = 2500UL;
constexpr uint8_t kLoraFragmentMaxAttempts = 3U;
constexpr uint32_t kLoraFragmentRetryBackoffMs = 250UL;
constexpr uint32_t kLoraPostAckGuardMs = 500UL;
constexpr uint32_t kLoraRxAssemblyTimeoutMs = 4000UL;
constexpr uint32_t kLoraTransactionPriorityMs = 15000UL;
constexpr uint32_t kLoraFragmentAssemblyTimeoutMs = 60000UL;
constexpr size_t kLoraReassemblyContextCount = 8U;
constexpr size_t kLoraPendingFrameCount = 4U;
constexpr uint32_t kLoraUartWriteTimeoutMs = 3000UL;
constexpr uint32_t kLoraTxCompleteTimeoutMs = 10000UL;
}

extern const char kWifiSsid[];
extern const char kWifiPassword[];
// SIM800 GPRS settings (Arduino names). Weak defaults live in
// config/NetworkDefaults.cpp; define them in AppConfig.cpp to override.
extern const char kApn[];
extern const char kNetworkUser[];
extern const char kNetworkPassword[];
extern const char kMqttServer[];
extern const char kMqttClientId[];
extern const char kMqttCompanyTopicPrefix[];
extern const char kMqttBroadcastTopic[];
extern const char kMqttGatewayCommandWildcardTopic[];

#endif
