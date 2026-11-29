#define APP_LOG_MODULE "LORA"
#include "platform/DebugLog.hpp"
#include "platform/Watchdog.hpp"
#include "radio/LoraLink.hpp"

#include "config/AppConfig.hpp"
#include "radio/AS32_Config.hpp"

#include "platform/Stm32Platform.hpp"
#include "config/RuntimeConfig.hpp"
#include <string.h>

static_assert(Platform::UartPort::RxCapacity >= 64U,
              "LoRa UART receive ring must hold at least one wire frame");

#if APP_ROLE == APP_ROLE_LORA_GATEWAY && defined(USE_ESP8266)
// Implemented by the gateway MQTT transport (Arduino: the ESP-AT stream). It
// only drains the modem UART during radio waits; it never sends AT or MQTT.
// The weak default keeps the radio layer independent of the transport.
__attribute__((weak)) void serviceGatewayModemRxDuringRadio() {}
#endif

namespace
{
constexpr uint8_t kMagic0 = 'E';
constexpr uint8_t kMagic1 = 'G';
constexpr uint8_t kFrameVersion = 1;
constexpr size_t kHeaderLength = 10U;
constexpr size_t kCrcLength = 2U;
constexpr size_t kFragmentHeaderLength = 9U;
constexpr size_t kMaxWireFrameLength = AppConfig::kLoraMaxWireFrameBytes;
constexpr size_t kMaxWirePayloadLength =
    kMaxWireFrameLength - kHeaderLength - kCrcLength;
constexpr size_t kFragmentDataLength =
    kMaxWirePayloadLength - kFragmentHeaderLength;
constexpr size_t kMaxBufferedLength =
    kHeaderLength + sizeof(LoraFrame::payload) + kCrcLength;
constexpr size_t kDiagnosticPrefixLength = 12U;
constexpr size_t kAckPayloadLength = 5U;
constexpr uint16_t kMaxFragmentMaskBits = 32U; // 640 B / 27 B = 24 fragments (Arduino)
// Single-frame uplink (Arduino): one CRC-protected frame for a whole Status or
// Telemetry that fits the radio FIFO; the gateway ACKs it with index 0xFF.
constexpr size_t kSingleUplinkWireLength = AppConfig::kLoraSingleUplinkMaxWireBytes;
constexpr size_t kSingleUplinkPayloadLength = kSingleUplinkWireLength - kHeaderLength - kCrcLength;
constexpr size_t kSingleUplinkDataLength = kSingleUplinkPayloadLength - kFragmentHeaderLength;
constexpr uint8_t kSingleUplinkAck = 0xFFU;

constexpr size_t wirePayloadLimit(LoraPayloadType type)
{
  return type == LoraPayloadType::TransportUplink ? kSingleUplinkPayloadLength : kMaxWirePayloadLength;
}

constexpr bool isReportType(LoraPayloadType type)
{
  return type == LoraPayloadType::StatusTelemetry || type == LoraPayloadType::SystemTelemetry;
}

static_assert(kMaxWireFrameLength <= 63U, "Legacy wire frames must fit the short format");
static_assert(kSingleUplinkWireLength > kMaxWireFrameLength && kSingleUplinkWireLength < 256U &&
              kSingleUplinkWireLength < Platform::UartPort::RxCapacity &&
              kSingleUplinkPayloadLength <= sizeof(LoraFrame::payload),
              "Extended uplinks must fit the radio FIFO and receive buffers");
static_assert(kFragmentDataLength > 0U,
              "LoRa wire frame is too small for fragment metadata");
static_assert(
    ((sizeof(LoraFrame::payload) + kFragmentDataLength - 1U) /
     kFragmentDataLength) <= kMaxFragmentMaskBits,
    "Fragment mask is too small for the logical payload capacity");

struct ReassemblyContext
{
  bool active;
  uint16_t sourceNodeId;
  uint16_t messageId;
  LoraPayloadType originalType;
  uint8_t fragmentCount;
  uint16_t totalLength;
  uint16_t logicalCrc;
  uint32_t receivedMask;
  size_t bytesReceived;
  uint32_t lastUpdateMs;
  uint8_t payload[sizeof(LoraFrame::payload)];
};

struct FragmentAckRecord
{
  bool valid;
  uint16_t ackSourceNodeId;
  uint16_t targetNodeId;
  uint16_t messageId;
  uint8_t fragmentIndex;
};

uint8_t g_rxBuffer[kMaxBufferedLength];
size_t g_rxLength = 0U;
uint32_t g_lastRxByteMs = 0U;

ReassemblyContext g_reassembly[AppConfig::kLoraReassemblyContextCount] = {};
LoraFrame g_pendingFrames[AppConfig::kLoraPendingFrameCount] = {};
size_t g_pendingHead = 0U;
size_t g_pendingCount = 0U;
FragmentAckRecord g_lastAck = {};
uint16_t g_nextMessageId = 1U;

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
// Recently delivered uplinks: a retransmission is re-ACKed, not delivered twice.
struct DeliveredFragment {
  uint16_t source, message, crc, length;
  LoraPayloadType type;
  uint32_t at;
};
DeliveredFragment g_delivered[16] = {};
unsigned g_deliveredNext = 0U;
#endif

uint32_t g_totalRawBytes = 0U;
uint32_t g_noiseDrops = 0U;
uint32_t g_versionDrops = 0U;
uint32_t g_networkDrops = 0U;
uint32_t g_lengthDrops = 0U;
uint32_t g_crcDrops = 0U;
uint32_t g_overflowDrops = 0U;
uint32_t g_timeoutDrops = 0U;
uint32_t g_fragmentDrops = 0U;
uint32_t g_fragmentTimeoutDrops = 0U;
uint32_t g_pendingDrops = 0U;
uint32_t g_totalRxFrames = 0U;
uint32_t g_totalTxFrames = 0U;
uint32_t g_totalRxWireFrames = 0U;
uint32_t g_totalTxWireFrames = 0U;
uint32_t g_totalTxBytes = 0U;
uint32_t g_fragmentAcksRx = 0U;
[[gnu::unused]] uint32_t g_fragmentAcksTx = 0U;
uint32_t g_fragmentAckTimeouts = 0U;
uint32_t g_fragmentRetries = 0U;
bool g_lastDataRssiValid = false;
int16_t g_lastDataRssiDbm = 0;
uint8_t g_lastDataRssiRaw = 0U;
bool g_lastEnvironmentRssiValid = false;
int16_t g_lastEnvironmentRssiDbm = 0;
uint8_t g_lastEnvironmentRssiRaw = 0U;
uint32_t g_lastRssiQueryWireFrameCount = 0U;
uint32_t g_rssiQuerySuccesses = 0U;
uint32_t g_rssiQueryFailures = 0U;

uint16_t crc16Ccitt(const uint8_t* data, size_t length)
{
  uint16_t crc = 0xFFFFU;
  for (size_t i = 0; i < length; ++i)
  {
    crc ^= static_cast<uint16_t>(data[i]) << 8;
    for (uint8_t bit = 0; bit < 8U; ++bit)
    {
      crc = (crc & 0x8000U)
          ? static_cast<uint16_t>((crc << 1) ^ 0x1021U)
          : static_cast<uint16_t>(crc << 1);
    }
  }
  return crc;
}

void printHexByte(uint8_t value)
{
  if (value < 0x10U)
  {
    APP_DEBUG_PRINT('0');
  }
  APP_DEBUG_PRINT(value, Platform::Hexadecimal);
}

void printHexWord(uint16_t value)
{
  printHexByte(static_cast<uint8_t>((value >> 8) & 0xFFU));
  printHexByte(static_cast<uint8_t>(value & 0xFFU));
}

void printHexOffset(size_t value)
{
  if (value < 0x1000U)
  {
    APP_DEBUG_PRINT('0');
  }
  if (value < 0x0100U)
  {
    APP_DEBUG_PRINT('0');
  }
  if (value < 0x0010U)
  {
    APP_DEBUG_PRINT('0');
  }
  APP_DEBUG_PRINT(static_cast<unsigned long>(value), Platform::Hexadecimal);
}

void printRawBytes(const char* label, const uint8_t* data, size_t length)
{
  APP_DEBUG_PRINT(label);
  APP_DEBUG_PRINT(" (");
  APP_DEBUG_PRINT(length);
  APP_DEBUG_PRINTLN(" bytes):");

  for (size_t i = 0; i < length; ++i)
  {
    if ((i % 16U) == 0U)
    {
      APP_DEBUG_PRINT("  ");
      printHexOffset(i);
      APP_DEBUG_PRINT(':');
    }

    APP_DEBUG_PRINT(' ');
    printHexByte(data[i]);

    if ((i % 16U) == 15U || i + 1U == length)
    {
      APP_DEBUG_PRINTLN();
    }
  }
}

void printDecodedHeader(
    const char* label,
    uint8_t version,
    uint16_t networkId,
    LoraPayloadType type,
    uint16_t sourceNodeId,
    size_t payloadLength,
    size_t totalLength,
    uint16_t crc)
{
  APP_DEBUG_PRINT(label);
  APP_DEBUG_PRINT(": version=");
  APP_DEBUG_PRINT(version);
  APP_DEBUG_PRINT(" network=0x");
  printHexWord(networkId);
  APP_DEBUG_PRINT(" type=");
  APP_DEBUG_PRINT(static_cast<uint8_t>(type));
  APP_DEBUG_PRINT(" source=");
  APP_DEBUG_PRINT(sourceNodeId);
  APP_DEBUG_PRINT(" payload=");
  APP_DEBUG_PRINT(payloadLength);
  APP_DEBUG_PRINT(" total=");
  APP_DEBUG_PRINT(totalLength);
  APP_DEBUG_PRINT(" crc=0x");
  printHexWord(crc);
  APP_DEBUG_PRINTLN();
}

void printRxPrefix()
{
  APP_DEBUG_PRINT("LoRa RX prefix:");
  const size_t count = g_rxLength < kDiagnosticPrefixLength
      ? g_rxLength
      : kDiagnosticPrefixLength;
  for (size_t i = 0; i < count; ++i)
  {
    APP_DEBUG_PRINT(' ');
    printHexByte(g_rxBuffer[i]);
  }
  APP_DEBUG_PRINTLN();
}

bool isApplicationType(LoraPayloadType type)
{
  return type == LoraPayloadType::StatusTelemetry ||
         type == LoraPayloadType::Command ||
         type == LoraPayloadType::Ack ||
         type == LoraPayloadType::BroadcastCommand ||
         type == LoraPayloadType::SystemTelemetry ||
         type == LoraPayloadType::WakeProbe ||
         type == LoraPayloadType::UplinkGrant;
}

void discardBytes(size_t count)
{
  if (count >= g_rxLength)
  {
    g_rxLength = 0U;
    g_lastRxByteMs = 0U;
    return;
  }

  memmove(g_rxBuffer, g_rxBuffer + count, g_rxLength - count);
  g_rxLength -= count;
}

size_t expectedBufferedFrameLength()
{
  if (g_rxLength < kHeaderLength ||
      g_rxBuffer[0] != kMagic0 ||
      g_rxBuffer[1] != kMagic1)
  {
    return 0U;
  }

  const uint16_t payloadLength =
      (static_cast<uint16_t>(g_rxBuffer[8]) << 8) |
      g_rxBuffer[9];
  if (payloadLength > wirePayloadLimit(static_cast<LoraPayloadType>(g_rxBuffer[5])))
  {
    return 0U;
  }

  return kHeaderLength + payloadLength + kCrcLength;
}

void expireIncompleteRxStream()
{
  if (g_rxLength == 0U || g_lastRxByteMs == 0U)
  {
    return;
  }

  const uint32_t idleMs = Platform::millis() - g_lastRxByteMs;
  if (idleMs < AppConfig::kLoraRxAssemblyTimeoutMs)
  {
    return;
  }

  APP_DEBUG_PRINT("LoRa RX wire timeout: buffered=");
  APP_DEBUG_PRINT(g_rxLength);
  const size_t expectedLength = expectedBufferedFrameLength();
  if (expectedLength > 0U)
  {
    APP_DEBUG_PRINT(" expected=");
    APP_DEBUG_PRINT(expectedLength);
  }
  APP_DEBUG_PRINT(" idle_ms=");
  APP_DEBUG_PRINTLN(idleMs);
  if (AppConfig::kEnableLoraErrorHexLogs)
  {
    printRawBytes("LoRa RX incomplete wire data", g_rxBuffer, g_rxLength);
  }

  ++g_timeoutDrops;
  g_rxLength = 0U;
  g_lastRxByteMs = 0U;
}

void drainLoraUart()
{
  bool receivedBytes = false;
  // Drain only what the assembly buffer can hold. The UART ring keeps the
  // rest, and processIncomingWireFrames() parses and drains again, so a
  // backlog after a long stall never discards complete frames.
  while (g_rxLength < sizeof(g_rxBuffer) && SerialLoRa.available() > 0)
  {
    const int value = SerialLoRa.read();
    if (value < 0)
    {
      break;
    }

    ++g_totalRawBytes;
    g_rxBuffer[g_rxLength++] = static_cast<uint8_t>(value);
    g_lastRxByteMs = Platform::millis();
    receivedBytes = true;
  }

  // Drain hardware bytes first so a delayed packet is never discarded only
  // because MQTT or ESP-AT temporarily blocked the application loop.
  if (!receivedBytes)
  {
    expireIncompleteRxStream();
  }
}

/** Arduino radioDelay(): keep ESP-AT receive moving during radio delays
 *  without MQTT or AT writes (Wi-Fi gateway only). */
void radioDelay(uint32_t ms)
{
#if APP_ROLE == APP_ROLE_LORA_GATEWAY && defined(USE_ESP8266)
  const uint32_t startMs = Platform::millis();
  serviceGatewayModemRxDuringRadio();
  while (Platform::millis() - startMs < ms)
  {
    Platform::delayMs(1);
    serviceGatewayModemRxDuringRadio();
  }
#else
  Platform::delayMs(ms);
#endif
}

bool writeLoraUartReliably(const uint8_t* data, size_t length)
{
  const uint32_t startMs = Platform::millis();
  for (size_t i = 0; i < length; ++i)
  {
    while (SerialLoRa.availableForWrite() <= 0)
    {
      if (Platform::millis() - startMs >= AppConfig::kLoraUartWriteTimeoutMs)
      {
        APP_DEBUG_PRINT("LoRa send failed: UART TX timeout after ");
        APP_DEBUG_PRINT(i);
        APP_DEBUG_PRINT('/');
        APP_DEBUG_PRINT(length);
        APP_DEBUG_PRINTLN(" bytes");
        return false;
      }
      Platform::yield();
    }

    if (SerialLoRa.write(data[i]) != 1U)
    {
      APP_DEBUG_PRINT("LoRa send failed: UART rejected byte index ");
      APP_DEBUG_PRINTLN(i);
      return false;
    }
#if APP_ROLE == APP_ROLE_LORA_GATEWAY && defined(USE_ESP8266)
    // Port: each byte is sent synchronously (~1 ms at 9600 baud) and there is
    // no TX ring to drain, so the modem UART is serviced between bytes instead
    // of in the Arduino's TX-drain wait. A 240-byte uplink frame takes ~250 ms.
    serviceGatewayModemRxDuringRadio();
#endif
  }

  SerialLoRa.flush();
  return true;
}

bool waitForAs32PacketComplete(uint32_t guardMs)
{
  const uint32_t busyStartMs = Platform::millis();
  bool sawBusy = false;
  while (Platform::millis() - busyStartMs < AppConfig::kLoraAuxBusyDetectTimeoutMs)
  {
    if (Platform::gpioRead(AppConfig::kLoraAuxPin) == GPIO_PIN_RESET)
    {
      sawBusy = true;
      break;
    }
    radioDelay(1);
  }

  if (sawBusy &&
      !AS32Config::waitForAuxHigh(
          AppConfig::kLoraAuxPin,
          AppConfig::kLoraTxCompleteTimeoutMs, radioDelay))
  {
    APP_LOG_ERROR("LoRa send failed: AS32 AUX remained busy");
    return false;
  }

  if (!sawBusy)
  {
    APP_DEBUG_PRINTLN("LoRa TX AUX busy pulse not observed; safety guard applied");
  }

  radioDelay(guardMs);
  return true;
}

bool transmitWireFrame(
    LoraPayloadType type,
    uint16_t sourceNodeId,
    const uint8_t* payload,
    size_t payloadLength,
    uint32_t guardMs,
    bool verbose)
{
  if ((payload == nullptr && payloadLength > 0U) ||
      payloadLength > wirePayloadLimit(type))
  {
    APP_LOG_ERROR("LoRa wire send failed: invalid payload length");
    return false;
  }

  serviceHardwareWatchdog(WatchdogStage::LoraTransmit);

  uint8_t frame[kSingleUplinkWireLength];
  size_t offset = 0U;
  frame[offset++] = kMagic0;
  frame[offset++] = kMagic1;
  frame[offset++] = kFrameVersion;
  frame[offset++] = static_cast<uint8_t>((AppConfig::kLoraNetworkId >> 8) & 0xFFU);
  frame[offset++] = static_cast<uint8_t>(AppConfig::kLoraNetworkId & 0xFFU);
  frame[offset++] = static_cast<uint8_t>(type);
  frame[offset++] = static_cast<uint8_t>((sourceNodeId >> 8) & 0xFFU);
  frame[offset++] = static_cast<uint8_t>(sourceNodeId & 0xFFU);
  frame[offset++] = static_cast<uint8_t>((payloadLength >> 8) & 0xFFU);
  frame[offset++] = static_cast<uint8_t>(payloadLength & 0xFFU);
  if (payloadLength > 0U)
  {
    memcpy(frame + offset, payload, payloadLength);
  }
  offset += payloadLength;

  const uint16_t crc = crc16Ccitt(frame, offset);
  frame[offset++] = static_cast<uint8_t>((crc >> 8) & 0xFFU);
  frame[offset++] = static_cast<uint8_t>(crc & 0xFFU);

  if (verbose && AppConfig::kEnableLoraFrameHexLogs)
  {
    printDecodedHeader(
        "LoRa TX wire header",
        kFrameVersion,
        AppConfig::kLoraNetworkId,
        type,
        sourceNodeId,
        payloadLength,
        offset,
        crc);
    printRawBytes("LoRa TX wire raw", frame, offset);
  }

  if (!AS32Config::waitForAuxHigh(
          AppConfig::kLoraAuxPin,
          AppConfig::kLoraTxCompleteTimeoutMs, radioDelay))
  {
    APP_LOG_ERROR("LoRa wire send failed: AS32 AUX was not ready");
    return false;
  }
  // AUX became ready: verified radio progress. Each stage (AUX, UART, TX
  // complete) gets its own IWDG window, as on the Arduino.
  serviceHardwareWatchdog(WatchdogStage::LoraTransmit);

  if (!writeLoraUartReliably(frame, offset))
  {
    return false;
  }
  serviceHardwareWatchdog(WatchdogStage::LoraTransmit);

  if (!waitForAs32PacketComplete(guardMs))
  {
    return false;
  }
  serviceHardwareWatchdog(WatchdogStage::LoraTransmit);

  ++g_totalTxWireFrames;
  g_totalTxBytes += offset;
  return true;
}

bool extractWireFrame(LoraFrame& frame)
{
  while (g_rxLength >= 2U &&
         (g_rxBuffer[0] != kMagic0 || g_rxBuffer[1] != kMagic1))
  {
    ++g_noiseDrops;
    discardBytes(1U);
  }

  if (g_rxLength < kHeaderLength)
  {
    return false;
  }

  if (g_rxBuffer[2] != kFrameVersion)
  {
    APP_DEBUG_PRINT("LoRa wire dropped: unsupported version received=");
    APP_DEBUG_PRINTLN(g_rxBuffer[2]);
    printRxPrefix();
    ++g_versionDrops;
    discardBytes(1U);
    return false;
  }

  const uint16_t networkId =
      (static_cast<uint16_t>(g_rxBuffer[3]) << 8) |
      g_rxBuffer[4];
  if (networkId != AppConfig::kLoraNetworkId)
  {
    APP_DEBUG_PRINT("LoRa wire dropped: wrong network ID received=0x");
    printHexWord(networkId);
    APP_DEBUG_PRINT(" expected=0x");
    printHexWord(AppConfig::kLoraNetworkId);
    APP_DEBUG_PRINTLN();
    printRxPrefix();
    ++g_networkDrops;
    discardBytes(1U);
    return false;
  }

  const uint16_t payloadLength =
      (static_cast<uint16_t>(g_rxBuffer[8]) << 8) |
      g_rxBuffer[9];
  if (payloadLength > wirePayloadLimit(static_cast<LoraPayloadType>(g_rxBuffer[5])))
  {
    APP_DEBUG_PRINT("LoRa wire dropped: payload exceeds safe limit length=");
    APP_DEBUG_PRINTLN(payloadLength);
    printRxPrefix();
    ++g_lengthDrops;
    discardBytes(1U);
    return false;
  }

  const size_t totalLength = kHeaderLength + payloadLength + kCrcLength;
  if (g_rxLength < totalLength)
  {
    return false;
  }

  const uint16_t receivedCrc =
      (static_cast<uint16_t>(g_rxBuffer[totalLength - 2U]) << 8) |
      g_rxBuffer[totalLength - 1U];
  const uint16_t calculatedCrc =
      crc16Ccitt(g_rxBuffer, totalLength - kCrcLength);
  if (receivedCrc != calculatedCrc)
  {
    APP_DEBUG_PRINT("LoRa wire dropped: CRC mismatch received=0x");
    printHexWord(receivedCrc);
    APP_DEBUG_PRINT(" calculated=0x");
    printHexWord(calculatedCrc);
    APP_DEBUG_PRINTLN();
    printRxPrefix();
    if (AppConfig::kEnableLoraErrorHexLogs)
    {
      printRawBytes("LoRa RX rejected wire", g_rxBuffer, totalLength);
    }
    ++g_crcDrops;
    discardBytes(1U);
    return false;
  }

  frame.type = static_cast<LoraPayloadType>(g_rxBuffer[5]);
  frame.sourceNodeId =
      (static_cast<uint16_t>(g_rxBuffer[6]) << 8) |
      g_rxBuffer[7];
  frame.payloadLength = payloadLength;
  if (payloadLength > 0U)
  {
    memcpy(frame.payload, g_rxBuffer + kHeaderLength, payloadLength);
  }

  if (AppConfig::kEnableLoraFrameHexLogs &&
      frame.type != LoraPayloadType::TransportFragmentAck)
  {
    printDecodedHeader(
        "LoRa RX wire header",
        g_rxBuffer[2],
        networkId,
        frame.type,
        frame.sourceNodeId,
        payloadLength,
        totalLength,
        receivedCrc);
    printRawBytes("LoRa RX wire raw", g_rxBuffer, totalLength);
  }

  discardBytes(totalLength);
  ++g_totalRxWireFrames;
  return true;
}

bool enqueuePendingFrame(const LoraFrame& frame)
{
  if (g_pendingCount >= AppConfig::kLoraPendingFrameCount)
  {
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
    // Prefer validated command/flash replies to routine Status if the app is behind.
    if (frame.type == LoraPayloadType::SystemTelemetry)
    {
      for (size_t i = 0; i < g_pendingCount; ++i)
      {
        LoraFrame& queued = g_pendingFrames[(g_pendingHead + i) % AppConfig::kLoraPendingFrameCount];
        if (queued.type == LoraPayloadType::StatusTelemetry)
        {
          queued = frame;
          ++g_pendingDrops;
          return true;
        }
      }
    }
#endif
    APP_DEBUG_PRINTLN("LoRa pending application queue full; frame dropped");
    ++g_pendingDrops;
    return false;
  }

  const size_t tail =
      (g_pendingHead + g_pendingCount) % AppConfig::kLoraPendingFrameCount;
  g_pendingFrames[tail] = frame;
  ++g_pendingCount;
  return true;
}

bool dequeuePendingFrame(LoraFrame& frame)
{
  if (g_pendingCount == 0U)
  {
    return false;
  }

  frame = g_pendingFrames[g_pendingHead];
  g_pendingHead =
      (g_pendingHead + 1U) % AppConfig::kLoraPendingFrameCount;
  --g_pendingCount;
  return true;
}

void resetReassemblyContext(ReassemblyContext& context)
{
  memset(&context, 0, sizeof(context));
}

ReassemblyContext* acquireReassemblyContext(
    uint16_t sourceNodeId,
    uint16_t messageId,
    LoraPayloadType originalType,
    uint8_t fragmentCount,
    uint16_t totalLength,
    uint16_t logicalCrc,
    uint8_t fragmentIndex)
{
  ReassemblyContext* inactive = nullptr;
  ReassemblyContext* sameSource = nullptr;
  ReassemblyContext* oldest = &g_reassembly[0];
  uint32_t oldestAge = 0U;
  const uint32_t now = Platform::millis();

  for (size_t i = 0; i < AppConfig::kLoraReassemblyContextCount; ++i)
  {
    ReassemblyContext& context = g_reassembly[i];
    if (context.active &&
        context.sourceNodeId == sourceNodeId &&
        context.messageId == messageId)
    {
      if (context.originalType != originalType ||
          context.fragmentCount != fragmentCount ||
          context.totalLength != totalLength ||
          context.logicalCrc != logicalCrc)
      {
        // A node can restart and reuse message ID 1 while an old partial
        // assembly is still alive. Fragment zero safely starts the new boot
        // session; later fragments may never replace an existing message.
        if (fragmentIndex != 0U)
        {
          APP_DEBUG_PRINTLN("LoRa fragment metadata changed inside one message; dropped");
          ++g_fragmentDrops;
          return nullptr;
        }

        APP_DEBUG_PRINT("LoRa reassembly restarted after node reset: source=");
        APP_DEBUG_PRINT(sourceNodeId);
        APP_DEBUG_PRINT(" message=");
        APP_DEBUG_PRINTLN(messageId);
        resetReassemblyContext(context);
        context.active = true;
        context.sourceNodeId = sourceNodeId;
        context.messageId = messageId;
        context.originalType = originalType;
        context.fragmentCount = fragmentCount;
        context.totalLength = totalLength;
        context.logicalCrc = logicalCrc;
        context.lastUpdateMs = now;
        return &context;
      }
      return &context;
    }

    if (!context.active && inactive == nullptr)
    {
      inactive = &context;
    }
    if (context.active && context.sourceNodeId == sourceNodeId)
    {
      sameSource = &context;
    }

    const uint32_t age = context.active ? (now - context.lastUpdateMs) : 0xFFFFFFFFUL;
    if (age > oldestAge)
    {
      oldestAge = age;
      oldest = &context;
    }
  }

  ReassemblyContext* selected = inactive != nullptr
      ? inactive
      : (sameSource != nullptr ? sameSource : oldest);
  if (selected->active)
  {
    APP_DEBUG_PRINT("LoRa reassembly context replaced: source=");
    APP_DEBUG_PRINT(selected->sourceNodeId);
    APP_DEBUG_PRINT(" message=");
    APP_DEBUG_PRINTLN(selected->messageId);
    ++g_fragmentDrops;
  }

  resetReassemblyContext(*selected);
  selected->active = true;
  selected->sourceNodeId = sourceNodeId;
  selected->messageId = messageId;
  selected->originalType = originalType;
  selected->fragmentCount = fragmentCount;
  selected->totalLength = totalLength;
  selected->logicalCrc = logicalCrc;
  selected->lastUpdateMs = now;
  return selected;
}

void expireReassemblyContexts()
{
  const uint32_t now = Platform::millis();
  for (size_t i = 0; i < AppConfig::kLoraReassemblyContextCount; ++i)
  {
    ReassemblyContext& context = g_reassembly[i];
    if (!context.active ||
        now - context.lastUpdateMs < AppConfig::kLoraFragmentAssemblyTimeoutMs)
    {
      continue;
    }

    APP_DEBUG_PRINT("LoRa fragment assembly timeout: source=");
    APP_DEBUG_PRINT(context.sourceNodeId);
    APP_DEBUG_PRINT(" message=");
    APP_DEBUG_PRINT(context.messageId);
    APP_DEBUG_PRINT(" mask=0x");
    APP_DEBUG_PRINT(static_cast<unsigned long>(context.receivedMask), Platform::Hexadecimal);
    APP_DEBUG_PRINTLN();
    ++g_fragmentTimeoutDrops;
    resetReassemblyContext(context);
  }
}

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
bool sendFragmentAck(
    uint16_t targetNodeId,
    uint16_t messageId,
    uint8_t fragmentIndex)
{
  uint8_t payload[kAckPayloadLength];
  payload[0] = static_cast<uint8_t>((targetNodeId >> 8) & 0xFFU);
  payload[1] = static_cast<uint8_t>(targetNodeId & 0xFFU);
  payload[2] = static_cast<uint8_t>((messageId >> 8) & 0xFFU);
  payload[3] = static_cast<uint8_t>(messageId & 0xFFU);
  payload[4] = fragmentIndex;

  APP_DEBUG_PRINT(fragmentIndex == kSingleUplinkAck ? "LoRa TX uplink ACK: target="
                                                    : "LoRa TX fragment ACK: target=");
  APP_DEBUG_PRINT(targetNodeId);
  APP_DEBUG_PRINT(" message=");
  APP_DEBUG_PRINT(messageId);
  if (fragmentIndex == kSingleUplinkAck) APP_DEBUG_PRINTLN();
  else {
    APP_DEBUG_PRINT(" part=");
    APP_DEBUG_PRINTLN(fragmentIndex + 1U);
  }

  if (!transmitWireFrame(
          LoraPayloadType::TransportFragmentAck,
          AppConfig::kGatewayNodeId,
          payload,
          sizeof(payload),
          AppConfig::kLoraFinalPacketGuardMs,
          false))
  {
    return false;
  }

  ++g_fragmentAcksTx;
  return true;
}
#endif

void handleFragmentAck(const LoraFrame& wireFrame)
{
  if (wireFrame.payloadLength != kAckPayloadLength)
  {
    APP_DEBUG_PRINTLN("LoRa fragment ACK dropped: invalid length");
    ++g_fragmentDrops;
    return;
  }

  g_lastAck.valid = true;
  g_lastAck.ackSourceNodeId = wireFrame.sourceNodeId;
  g_lastAck.targetNodeId =
      (static_cast<uint16_t>(wireFrame.payload[0]) << 8) |
      wireFrame.payload[1];
  g_lastAck.messageId =
      (static_cast<uint16_t>(wireFrame.payload[2]) << 8) |
      wireFrame.payload[3];
  g_lastAck.fragmentIndex = wireFrame.payload[4];
  ++g_fragmentAcksRx;

  APP_DEBUG_PRINT(g_lastAck.fragmentIndex == kSingleUplinkAck ? "LoRa RX uplink ACK: from="
                                                              : "LoRa RX fragment ACK: from=");
  APP_DEBUG_PRINT(g_lastAck.ackSourceNodeId);
  APP_DEBUG_PRINT(" target=");
  APP_DEBUG_PRINT(g_lastAck.targetNodeId);
  APP_DEBUG_PRINT(" message=");
  APP_DEBUG_PRINT(g_lastAck.messageId);
  if (g_lastAck.fragmentIndex == kSingleUplinkAck) APP_DEBUG_PRINTLN();
  else {
    APP_DEBUG_PRINT(" part=");
    APP_DEBUG_PRINTLN(g_lastAck.fragmentIndex + 1U);
  }
}

bool handleFragmentFrame(const LoraFrame& wireFrame, LoraFrame& completedFrame)
{
  if (wireFrame.payloadLength < kFragmentHeaderLength)
  {
    APP_DEBUG_PRINTLN("LoRa fragment dropped: metadata is incomplete");
    ++g_fragmentDrops;
    return false;
  }

  const LoraPayloadType originalType =
      static_cast<LoraPayloadType>(wireFrame.payload[0]);
  const uint16_t messageId =
      (static_cast<uint16_t>(wireFrame.payload[1]) << 8) |
      wireFrame.payload[2];
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  const bool singleUplink = wireFrame.type == LoraPayloadType::TransportUplink;
#else
  constexpr bool singleUplink = false;
#endif
  const size_t chunkLimit = singleUplink ? kSingleUplinkDataLength : kFragmentDataLength;
  const uint8_t fragmentIndex = wireFrame.payload[3];
  const uint8_t fragmentCount = wireFrame.payload[4];
  const uint16_t totalLength =
      (static_cast<uint16_t>(wireFrame.payload[5]) << 8) |
      wireFrame.payload[6];
  const uint16_t logicalCrc =
      (static_cast<uint16_t>(wireFrame.payload[7]) << 8) |
      wireFrame.payload[8];
  const size_t chunkLength = wireFrame.payloadLength - kFragmentHeaderLength;

  const size_t expectedFragmentCount = totalLength == 0U
      ? 1U
      : (totalLength + chunkLimit - 1U) / chunkLimit;
  const size_t fragmentOffset =
      static_cast<size_t>(fragmentIndex) * chunkLimit;
  const size_t remaining = fragmentOffset < totalLength
      ? totalLength - fragmentOffset
      : 0U;
  const size_t expectedChunkLength = remaining < chunkLimit ? remaining : chunkLimit;

  if (!isApplicationType(originalType) ||
      (singleUplink && (!isReportType(originalType) || fragmentCount != 1U ||
                        wireFrame.sourceNodeId == AppConfig::kGatewayNodeId || totalLength == 0U)) ||
      messageId == 0U ||
      totalLength > sizeof(completedFrame.payload) ||
      fragmentCount == 0U ||
      fragmentCount > kMaxFragmentMaskBits ||
      expectedFragmentCount != fragmentCount ||
      fragmentIndex >= fragmentCount ||
      chunkLength != expectedChunkLength)
  {
    APP_DEBUG_PRINT("LoRa fragment dropped: invalid metadata source=");
    APP_DEBUG_PRINT(wireFrame.sourceNodeId);
    APP_DEBUG_PRINT(" message=");
    APP_DEBUG_PRINT(messageId);
    APP_DEBUG_PRINT(" part=");
    APP_DEBUG_PRINT(fragmentIndex + 1U);
    APP_DEBUG_PRINT('/');
    APP_DEBUG_PRINTLN(fragmentCount);
    ++g_fragmentDrops;
    return false;
  }

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  const bool confirm = wireFrame.sourceNodeId != AppConfig::kGatewayNodeId;
  const uint8_t ackIndex = singleUplink ? kSingleUplinkAck : fragmentIndex;
  if (confirm)
  {
    for (const auto& delivered : g_delivered)
    {
      if (delivered.source == wireFrame.sourceNodeId && delivered.message == messageId &&
          delivered.crc == logicalCrc && delivered.length == totalLength && delivered.type == originalType &&
          Platform::millis() - delivered.at < AppConfig::kLoraFragmentAssemblyTimeoutMs)
      {
        sendFragmentAck(wireFrame.sourceNodeId, messageId, ackIndex);
        return false;
      }
    }
  }
#endif
  ReassemblyContext* context = acquireReassemblyContext(
      wireFrame.sourceNodeId,
      messageId,
      originalType,
      fragmentCount,
      totalLength,
      logicalCrc,
      fragmentIndex);
  if (context == nullptr)
  {
    return false;
  }

  const uint32_t fragmentBit = 1UL << fragmentIndex;
  const bool duplicate = (context->receivedMask & fragmentBit) != 0U;
  if (!duplicate)
  {
    if (chunkLength > 0U)
    {
      memcpy(
          context->payload + fragmentOffset,
          wireFrame.payload + kFragmentHeaderLength,
          chunkLength);
    }
    context->receivedMask |= fragmentBit;
    context->bytesReceived += chunkLength;
  }
  context->lastUpdateMs = Platform::millis();

  APP_DEBUG_PRINT(singleUplink ? "LoRa RX single-frame uplink: source=" :
      (duplicate ? "LoRa RX duplicate fragment: source=" : "LoRa RX fragment: source="));
  APP_DEBUG_PRINT(wireFrame.sourceNodeId);
  APP_DEBUG_PRINT(" message=");
  APP_DEBUG_PRINT(messageId);
  APP_DEBUG_PRINT(" part=");
  APP_DEBUG_PRINT(fragmentIndex + 1U);
  APP_DEBUG_PRINT('/');
  APP_DEBUG_PRINT(fragmentCount);
  APP_DEBUG_PRINT(" data=");
  APP_DEBUG_PRINT(chunkLength);
  APP_DEBUG_PRINT(" mask=0x");
  APP_DEBUG_PRINT(static_cast<unsigned long>(context->receivedMask), Platform::Hexadecimal);
  APP_DEBUG_PRINTLN();

  const uint32_t completeMask = fragmentCount >= 32U
      ? 0xFFFFFFFFUL
      : static_cast<uint32_t>((1UL << fragmentCount) - 1UL);
  if (context->receivedMask != completeMask ||
      context->bytesReceived != context->totalLength)
  {
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
    // Arduino: a fragment is ACKed only after it is stored.
    if (confirm) sendFragmentAck(wireFrame.sourceNodeId, messageId, ackIndex);
#endif
    return false;
  }

  const uint16_t calculatedLogicalCrc =
      crc16Ccitt(context->payload, context->totalLength);
  if (calculatedLogicalCrc != context->logicalCrc)
  {
    APP_DEBUG_PRINT("LoRa logical message dropped: CRC mismatch source=");
    APP_DEBUG_PRINT(context->sourceNodeId);
    APP_DEBUG_PRINT(" message=");
    APP_DEBUG_PRINT(context->messageId);
    APP_DEBUG_PRINT(" received=0x");
    printHexWord(context->logicalCrc);
    APP_DEBUG_PRINT(" calculated=0x");
    printHexWord(calculatedLogicalCrc);
    APP_DEBUG_PRINTLN();
    ++g_fragmentDrops;
    resetReassemblyContext(*context);
    return false;
  }

  completedFrame.type = context->originalType;
  completedFrame.sourceNodeId = context->sourceNodeId;
  completedFrame.payloadLength = context->totalLength;
  if (context->totalLength > 0U)
  {
    memcpy(
        completedFrame.payload,
        context->payload,
        context->totalLength);
  }

  APP_LOG_INFO("rx_complete source=%u message=%u type=%s fragments=%u bytes=%u logical_crc=verified",
      static_cast<unsigned>(context->sourceNodeId), static_cast<unsigned>(context->messageId),
      WiotDebug::frameName(static_cast<uint8_t>(context->originalType)),
      static_cast<unsigned>(context->fragmentCount), static_cast<unsigned>(context->totalLength));

#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  if (confirm)
  {
    // Keep the completed context pending if the application cannot retain it.
    // A retransmission of this fragment can recover when queue space opens.
    if (!enqueuePendingFrame(completedFrame)) return false;
    ++g_totalRxFrames;
    g_delivered[g_deliveredNext] = {wireFrame.sourceNodeId, messageId, logicalCrc,
        totalLength, originalType, Platform::millis()};
    g_deliveredNext = (g_deliveredNext + 1U) % (sizeof(g_delivered) / sizeof(g_delivered[0]));
    resetReassemblyContext(*context);
    sendFragmentAck(wireFrame.sourceNodeId, messageId, ackIndex);
    return false;  // Already admitted to the application queue.
  }
#endif
  resetReassemblyContext(*context);
  return true;
}

void processWireFrame(const LoraFrame& wireFrame)
{
  if (wireFrame.type == LoraPayloadType::TransportFragmentAck)
  {
    handleFragmentAck(wireFrame);
    return;
  }

  LoraFrame logicalFrame;
  if (wireFrame.type == LoraPayloadType::TransportFragment
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
      || wireFrame.type == LoraPayloadType::TransportUplink
#endif
      )
  {
    if (!handleFragmentFrame(wireFrame, logicalFrame))
    {
      return;
    }
  }
  else
  {
    if (!isApplicationType(wireFrame.type))
    {
      APP_DEBUG_PRINT("LoRa wire dropped: unknown payload type=");
      APP_DEBUG_PRINTLN(static_cast<uint8_t>(wireFrame.type));
      ++g_fragmentDrops;
      return;
    }
    logicalFrame = wireFrame;
  }

  ++g_totalRxFrames;
  enqueuePendingFrame(logicalFrame);
}

void processIncomingWireFrames()
{
  expireReassemblyContexts();
  for (;;)
  {
    drainLoraUart();
    while (true)
    {
      const size_t beforeLength = g_rxLength;
      LoraFrame wireFrame;
      if (extractWireFrame(wireFrame))
      {
        processWireFrame(wireFrame);
        continue;
      }

      // An invalid header/CRC discards at least one byte. Continue immediately
      // so the next real magic word is recovered in the same application pass.
      if (g_rxLength < beforeLength)
      {
        continue;
      }
      break;
    }
    if (g_rxLength < sizeof(g_rxBuffer) || SerialLoRa.available() <= 0)
    {
      break;
    }
    // Defensive: a full buffer that yields no frame cannot be valid data.
    APP_DEBUG_PRINTLN("LoRa software RX buffer overflow; resyncing");
    ++g_overflowDrops;
    g_rxLength = 0U;
  }
}

bool waitForFragmentAck(
    uint16_t targetNodeId,
    uint16_t messageId,
    uint8_t fragmentIndex)
{
  const uint32_t startMs = Platform::millis();
#if APP_LORA_COORDINATED
  constexpr uint32_t ackTimeoutMs = AppConfig::kLoraCoordinatedAckTimeoutMs;
#else
  constexpr uint32_t ackTimeoutMs = AppConfig::kLoraFragmentAckTimeoutMs;
#endif
  while (Platform::millis() - startMs < ackTimeoutMs)
  {
    // Bounded by the ACK timeout; a stalled transport still ends.
    serviceHardwareWatchdog(WatchdogStage::LoraAckWait);
    processIncomingWireFrames();
    if (g_lastAck.valid &&
        g_lastAck.ackSourceNodeId == AppConfig::kGatewayNodeId &&
        g_lastAck.targetNodeId == targetNodeId &&
        g_lastAck.messageId == messageId &&
        g_lastAck.fragmentIndex == fragmentIndex)
    {
      g_lastAck.valid = false;
      return true;
    }
    radioDelay(2);
    Platform::yield();
  }

  ++g_fragmentAckTimeouts;
  return false;
}

uint16_t allocateMessageId()
{
  const uint16_t result = g_nextMessageId;
  ++g_nextMessageId;
  if (g_nextMessageId == 0U)
  {
    g_nextMessageId = 1U;
  }
  return result == 0U ? 1U : result;
}

bool nodeUplinkRequiresAck(uint16_t sourceNodeId)
{
#if APP_ROLE == APP_ROLE_SENSOR_NODE && APP_UPLINK == APP_UPLINK_LORA_TO_GATEWAY
  return sourceNodeId != AppConfig::kGatewayNodeId;
#else
  (void)sourceNodeId;
  return false;
#endif
}

void refreshRssiDiagnosticsIfSafe()
{
  if (!AppConfig::kLoraModuleSupportsRssi ||
      !AppConfig::kEnableAs32RssiDiagnostics ||
      g_totalRxWireFrames == 0U ||
      g_totalRxWireFrames == g_lastRssiQueryWireFrameCount)
  {
    return;
  }

  // Read-only RSSI replies share the radio UART with application data. Only
  // query after a complete transaction, with no UART/parser bytes pending.
  if (g_rxLength != 0U ||
      SerialLoRa.available() > 0 ||
      Platform::gpioRead(AppConfig::kLoraAuxPin) == GPIO_PIN_RESET ||
      isLoraReceiveTransactionActive())
  {
    return;
  }

  const uint32_t sampledWireFrameCount = g_totalRxWireFrames;
  AS32Config::RssiReadings readings = {};
  const bool queried = AS32Config::queryRssi(
      SerialLoRa,
      AppConfig::kLoraAuxPin,
      readings);

  g_lastRssiQueryWireFrameCount = sampledWireFrameCount;
  if (!queried)
  {
    ++g_rssiQueryFailures;
    return;
  }

  ++g_rssiQuerySuccesses;
  if (readings.dataValid)
  {
    g_lastDataRssiValid = true;
    g_lastDataRssiDbm = readings.dataDbm;
    g_lastDataRssiRaw = readings.dataRaw;
  }
  if (readings.environmentValid)
  {
    g_lastEnvironmentRssiValid = true;
    g_lastEnvironmentRssiDbm = readings.environmentDbm;
    g_lastEnvironmentRssiRaw = readings.environmentRaw;
  }
}
}

void initializeLoraLink()
{
  Platform::configureOutput(AppConfig::kLoraMd0Pin, GPIO_PIN_RESET);
  Platform::configureOutput(AppConfig::kLoraMd1Pin, GPIO_PIN_RESET);
  Platform::configureInput(AppConfig::kLoraAuxPin);

  AS32Config::printConfigSummary(SerialMon);
  AS32Config::applyConfigurationIfEnabled(
      SerialLoRa,
      SerialMon,
      AppConfig::kLoraMd0Pin,
      AppConfig::kLoraMd1Pin,
      AppConfig::kLoraAuxPin);

  Platform::gpioWrite(AppConfig::kLoraMd0Pin, GPIO_PIN_RESET);
  Platform::gpioWrite(AppConfig::kLoraMd1Pin, GPIO_PIN_RESET);
  Platform::delayMs(5);

  SerialLoRa.begin(AS32Config::kUartBaudRate, AS32Config::kSerialMode);
  Platform::delayMs(100);

  APP_DEBUG_PRINT("AS32 LoRa V1 reliable transport ready: network=0x");
  printHexWord(AppConfig::kLoraNetworkId);
  APP_DEBUG_PRINT(" baud=");
  APP_DEBUG_PRINTLN(AS32Config::kUartBaudRate);
  APP_DEBUG_PRINT("LoRa transport: wire_max=");
  APP_DEBUG_PRINT(kMaxWireFrameLength);
  APP_DEBUG_PRINT(" direct_payload=");
  APP_DEBUG_PRINT(kMaxWirePayloadLength);
  APP_DEBUG_PRINT(" fragment_data=");
  APP_DEBUG_PRINT(kFragmentDataLength);
  APP_DEBUG_PRINT(" single_uplink_data=");
  APP_DEBUG_PRINT(kSingleUplinkDataLength);
  APP_DEBUG_PRINT(" UART_RX=");
  APP_DEBUG_PRINT(Platform::UartPort::RxCapacity);
  APP_DEBUG_PRINT(" UART_TX=");
  APP_DEBUG_PRINTLN(0U); // HAL transmit is blocking: no TX ring
  if (!AppConfig::kLoraModuleSupportsRssi)
  {
    APP_DEBUG_PRINTLN(
        "RSSI: unsupported by E32-TTL-100 UART firmware; dBm queries disabled");
  }
}

void serviceLoraInput()
{
  processIncomingWireFrames();
}

bool isLoraReceiveTransactionActive()
{
  expireReassemblyContexts();
  const uint32_t now = Platform::millis();
#if APP_ROLE == APP_ROLE_LORA_GATEWAY
  // The module may output one UART frame in multiple RF packet bursts.
  if (g_rxLength < expectedBufferedFrameLength() &&
      now - g_lastRxByteMs < AppConfig::kLoraRxAssemblyTimeoutMs) return true;
#endif
  for (size_t i = 0; i < AppConfig::kLoraReassemblyContextCount; ++i)
  {
    const ReassemblyContext& context = g_reassembly[i];
    if (context.active && context.bytesReceived < context.totalLength &&
        now - context.lastUpdateMs < AppConfig::kLoraTransactionPriorityMs)
    {
      return true;
    }
  }
  return false;
}

bool loraCanStartTransmission()
{
  serviceLoraInput();
  return !g_pendingCount && !g_rxLength && !SerialLoRa.available() &&
         Platform::gpioRead(AppConfig::kLoraAuxPin) == GPIO_PIN_SET && !isLoraReceiveTransactionActive();
}

bool sendLoraFrame(
    LoraPayloadType type,
    uint16_t sourceNodeId,
    const uint8_t* payload,
    size_t payloadLength)
{
  serviceHardwareWatchdog();
  if ((payload == nullptr && payloadLength > 0U) ||
      payloadLength > sizeof(LoraFrame::payload) ||
      !isApplicationType(type))
  {
    APP_LOG_ERROR("LoRa send failed: invalid logical payload");
    return false;
  }

  const bool requireAck = nodeUplinkRequiresAck(sourceNodeId);
  const bool singleUplink = APP_LORA_SINGLE_FRAME_UPLINK && requireAck &&
      isReportType(type) && payloadLength > 0U && payloadLength <= kSingleUplinkDataLength;
  const size_t chunkLimit = singleUplink ? kSingleUplinkDataLength : kFragmentDataLength;
  if (!requireAck && payloadLength <= kMaxWirePayloadLength)
  {
    const bool transmitted = transmitWireFrame(
        type,
        sourceNodeId,
        payload,
        payloadLength,
        AppConfig::kLoraFinalPacketGuardMs,
        true);
    serviceHardwareWatchdog();
    if (!transmitted)
    {
      return false;
    }

    ++g_totalTxFrames;
    APP_LOG_INFO("tx_complete source=%u type=%s fragments=1 bytes=%lu stage=radio_write_accepted peer_receipt=unconfirmed",
        static_cast<unsigned>(sourceNodeId), WiotDebug::frameName(static_cast<uint8_t>(type)),
        static_cast<unsigned long>(payloadLength));
    return true;
  }

  const uint16_t messageId = allocateMessageId();
  const uint16_t logicalCrc = crc16Ccitt(payload, payloadLength);
  const uint8_t fragmentCount = static_cast<uint8_t>(payloadLength == 0U
      ? 1U
      : (payloadLength + chunkLimit - 1U) / chunkLimit);

  APP_LOG_INFO("tx_begin source=%u message=%u type=%s bytes=%lu fragments=%u ack_required=%u crc=0x%04X",
      static_cast<unsigned>(sourceNodeId), static_cast<unsigned>(messageId),
      WiotDebug::frameName(static_cast<uint8_t>(type)), static_cast<unsigned long>(payloadLength),
      static_cast<unsigned>(fragmentCount), static_cast<unsigned>(requireAck),
      static_cast<unsigned>(logicalCrc));

  for (uint8_t fragmentIndex = 0U;
       fragmentIndex < fragmentCount;
       ++fragmentIndex)
  {
    serviceHardwareWatchdog();
    const size_t fragmentOffset =
        static_cast<size_t>(fragmentIndex) * chunkLimit;
    const size_t remaining = fragmentOffset < payloadLength
        ? payloadLength - fragmentOffset
        : 0U;
    const size_t chunkLength = remaining < chunkLimit ? remaining : chunkLimit;

    uint8_t fragmentPayload[kSingleUplinkPayloadLength];
    fragmentPayload[0] = static_cast<uint8_t>(type);
    fragmentPayload[1] = static_cast<uint8_t>((messageId >> 8) & 0xFFU);
    fragmentPayload[2] = static_cast<uint8_t>(messageId & 0xFFU);
    fragmentPayload[3] = fragmentIndex;
    fragmentPayload[4] = fragmentCount;
    fragmentPayload[5] = static_cast<uint8_t>((payloadLength >> 8) & 0xFFU);
    fragmentPayload[6] = static_cast<uint8_t>(payloadLength & 0xFFU);
    fragmentPayload[7] = static_cast<uint8_t>((logicalCrc >> 8) & 0xFFU);
    fragmentPayload[8] = static_cast<uint8_t>(logicalCrc & 0xFFU);
    if (chunkLength > 0U)
    {
      memcpy(
          fragmentPayload + kFragmentHeaderLength,
          payload + fragmentOffset,
          chunkLength);
    }
    const size_t fragmentPayloadLength =
        kFragmentHeaderLength + chunkLength;

    // Coordinated mode: the first fragment gets one attempt; a lost grant
    // window is retried on the next grant instead of holding the channel.
    const uint8_t attempts = requireAck
#if APP_LORA_COORDINATED
        && fragmentIndex != 0U
#endif
        ? AppConfig::kLoraFragmentMaxAttempts : 1U;
    bool fragmentDelivered = false;
    for (uint8_t attempt = 1U; attempt <= attempts; ++attempt)
    {
      // Each ACK wait is bounded to 12 seconds, below the 30-second IWDG
      // deadline. Refresh only between attempts, never inside the wait loop.
      serviceHardwareWatchdog();
      APP_LOG_INFO("tx_%s message=%u part=%u/%u bytes=%lu attempt=%u/%u",
          singleUplink ? "single_uplink" : "fragment", static_cast<unsigned>(messageId),
          static_cast<unsigned>(fragmentIndex + 1U),
          static_cast<unsigned>(fragmentCount), static_cast<unsigned long>(chunkLength),
          static_cast<unsigned>(attempt), static_cast<unsigned>(attempts));

      g_lastAck.valid = false;
      const bool hasNextFragment = fragmentIndex + 1U < fragmentCount;
      const uint32_t guardMs = requireAck
          ? AppConfig::kLoraFinalPacketGuardMs
          : (hasNextFragment
              ? AppConfig::kLoraInterPacketGuardMs
              : AppConfig::kLoraFinalPacketGuardMs);
      const bool transmitted = transmitWireFrame(
          singleUplink ? LoraPayloadType::TransportUplink : LoraPayloadType::TransportFragment,
          sourceNodeId,
          fragmentPayload,
          fragmentPayloadLength,
          guardMs,
          true);
      serviceHardwareWatchdog();
      if (!transmitted)
      {
        continue;
      }

      const bool acknowledged = !requireAck ||
          waitForFragmentAck(sourceNodeId, messageId,
                             singleUplink ? kSingleUplinkAck : fragmentIndex);
      serviceHardwareWatchdog();
      if (acknowledged)
      {
        fragmentDelivered = true;
        if (requireAck && hasNextFragment)
        {
          // The ACK proves that the gateway received this part. Give both
          // half-duplex AS32 modules a quiet turnaround interval before the
          // next data fragment starts.
          radioDelay(AppConfig::kLoraPostAckGuardMs);
          serviceHardwareWatchdog();
        }
        break;
      }

      if (attempt < attempts)
      {
        ++g_fragmentRetries;
        const uint32_t jitter = static_cast<uint32_t>(
            (sourceNodeId * 37U + messageId * 17U +
             fragmentIndex * 53U + attempt * 97U) % 251U);
        const uint32_t backoffMs =
            AppConfig::kLoraFragmentRetryBackoffMs + jitter;
        APP_LOG_WARN("tx_retry message=%u part=%u reason=fragment_ack_timeout backoff_ms=%lu",
            static_cast<unsigned>(messageId), static_cast<unsigned>(fragmentIndex + 1U),
            static_cast<unsigned long>(backoffMs));
        radioDelay(backoffMs);
        serviceHardwareWatchdog();
      }
    }

    if (!fragmentDelivered)
    {
      APP_LOG_ERROR("tx_failed source=%u message=%u part=%u/%u reason=fragment_attempts_exhausted",
          sourceNodeId, messageId, fragmentIndex + 1U, fragmentCount);
      return false;
    }
  }

  ++g_totalTxFrames;
  APP_LOG_INFO("tx_complete source=%u message=%u type=%s fragments=%u bytes=%lu stage=transport_acknowledged server_receipt=unconfirmed",
      static_cast<unsigned>(sourceNodeId), static_cast<unsigned>(messageId),
      WiotDebug::frameName(static_cast<uint8_t>(type)), static_cast<unsigned>(fragmentCount),
      static_cast<unsigned long>(payloadLength));
  serviceHardwareWatchdog();
  return true;
}

bool receiveLoraFrame(LoraFrame& frame)
{
  processIncomingWireFrames();
  return dequeuePendingFrame(frame);
}

void printLoraDiagnostics()
{
  refreshRssiDiagnosticsIfSafe();

  APP_DEBUG_PRINT("LoRa diag: raw=");
  APP_DEBUG_PRINT(g_totalRawBytes);
  APP_DEBUG_PRINT(" buffer=");
  APP_DEBUG_PRINT(g_rxLength);
  APP_DEBUG_PRINT(" noise=");
  APP_DEBUG_PRINT(g_noiseDrops);
  APP_DEBUG_PRINT(" version=");
  APP_DEBUG_PRINT(g_versionDrops);
  APP_DEBUG_PRINT(" network=");
  APP_DEBUG_PRINT(g_networkDrops);
  APP_DEBUG_PRINT(" length=");
  APP_DEBUG_PRINT(g_lengthDrops);
  APP_DEBUG_PRINT(" crc=");
  APP_DEBUG_PRINT(g_crcDrops);
  APP_DEBUG_PRINT(" overflow=");
  APP_DEBUG_PRINT(g_overflowDrops);
  APP_DEBUG_PRINT(" timeout=");
  APP_DEBUG_PRINT(g_timeoutDrops);
  APP_DEBUG_PRINT(" frag_drop=");
  APP_DEBUG_PRINT(g_fragmentDrops);
  APP_DEBUG_PRINT(" frag_timeout=");
  APP_DEBUG_PRINT(g_fragmentTimeoutDrops);
  APP_DEBUG_PRINT(" queue_drop=");
  APP_DEBUG_PRINT(g_pendingDrops);
  APP_DEBUG_PRINT(" rx_frames=");
  APP_DEBUG_PRINT(g_totalRxFrames);
  APP_DEBUG_PRINT(" tx_frames=");
  APP_DEBUG_PRINT(g_totalTxFrames);
  APP_DEBUG_PRINT(" wire_rx=");
  APP_DEBUG_PRINT(g_totalRxWireFrames);
  APP_DEBUG_PRINT(" wire_tx=");
  APP_DEBUG_PRINT(g_totalTxWireFrames);
  APP_DEBUG_PRINT(" ack_rx=");
  APP_DEBUG_PRINT(g_fragmentAcksRx);
  APP_DEBUG_PRINT(" ack_tx=");
  APP_DEBUG_PRINT(g_fragmentAcksTx);
  APP_DEBUG_PRINT(" retries=");
  APP_DEBUG_PRINT(g_fragmentRetries);
  APP_DEBUG_PRINT(" ack_timeout=");
  APP_DEBUG_PRINT(g_fragmentAckTimeouts);
  APP_DEBUG_PRINT(" tx_bytes=");
  APP_DEBUG_PRINT(g_totalTxBytes);
  if (!AppConfig::kLoraModuleSupportsRssi)
  {
    APP_DEBUG_PRINTLN(
        " last_rx_rssi=UNSUPPORTED ambient_rssi=UNSUPPORTED"
        " rssi_note=E32-TTL-100_has_no_UART_RSSI");
    return;
  }
  APP_DEBUG_PRINT(" last_rx_rssi=");
  if (g_lastDataRssiValid)
  {
    APP_DEBUG_PRINT(g_lastDataRssiDbm);
    APP_DEBUG_PRINT(" dBm(raw=");
    APP_DEBUG_PRINT(g_lastDataRssiRaw);
    APP_DEBUG_PRINT(')');
  }
  else
  {
    APP_DEBUG_PRINT("N/A dBm");
  }
  APP_DEBUG_PRINT(" ambient_rssi=");
  if (g_lastEnvironmentRssiValid)
  {
    APP_DEBUG_PRINT(g_lastEnvironmentRssiDbm);
    APP_DEBUG_PRINT(" dBm(raw=");
    APP_DEBUG_PRINT(g_lastEnvironmentRssiRaw);
    APP_DEBUG_PRINT(')');
  }
  else
  {
    APP_DEBUG_PRINT("N/A dBm");
  }
  APP_DEBUG_PRINT(" rssi_ok=");
  APP_DEBUG_PRINT(g_rssiQuerySuccesses);
  APP_DEBUG_PRINT(" rssi_fail=");
  APP_DEBUG_PRINTLN(g_rssiQueryFailures);
}

void printLoraFrameSummary(const LoraFrame& frame, const char* prefix)
{
  (void)frame; (void)prefix;
  APP_LOG_INFO("%s source=%u type=%s(%u) bytes=%lu",
      prefix, static_cast<unsigned>(frame.sourceNodeId),
      WiotDebug::frameName(static_cast<uint8_t>(frame.type)),
      static_cast<unsigned>(frame.type), static_cast<unsigned long>(frame.payloadLength));
}

/* ===================== Low-power support (Arduino LoraLink.cpp 1243-1380) =====================
 * Same E32/AS32 mode sequences, AUX checks and delays as the Arduino. */
bool isLoraIdleForPowerDown()
{
  processIncomingWireFrames();
  if (g_rxLength != 0U || g_pendingCount != 0U || SerialLoRa.available() > 0 ||
      Platform::gpioRead(AppConfig::kLoraAuxPin) == GPIO_PIN_RESET)
  {
    return false;
  }
  for (size_t i = 0; i < AppConfig::kLoraReassemblyContextCount; ++i)
  {
    if (g_reassembly[i].active) return false;
  }
  return true;
}

bool prepareLoraForPowerDown(uint32_t timeoutMs)
{
  const uint32_t startMs = Platform::millis();
  while (!isLoraIdleForPowerDown())
  {
    // A completed command must return to pollLoraCommands() for processing.
    if (g_pendingCount != 0U || Platform::millis() - startMs >= timeoutMs) return false;
    Platform::watchdogRefresh();
    Platform::delayMs(2U);
  }
  SerialLoRa.flush();
  if (!AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin, timeoutMs)) return false;
  // E32/AS32 Mode 3 (M0=1, M1=1): no RF reception; used only after the command window.
  Platform::gpioWrite(AppConfig::kLoraMd0Pin, GPIO_PIN_SET);
  Platform::gpioWrite(AppConfig::kLoraMd1Pin, GPIO_PIN_SET);
  Platform::delayMs(10U);
  if (!AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin, timeoutMs))
  {
    Platform::gpioWrite(AppConfig::kLoraMd0Pin, GPIO_PIN_RESET);
    Platform::gpioWrite(AppConfig::kLoraMd1Pin, GPIO_PIN_RESET);
    Platform::delayMs(10U);
    return false;
  }
  SerialLoRa.end(); // timed Standby loses the UART state anyway
  return true;
}

bool prepareLoraForWakeOnRadio(uint32_t timeoutMs)
{
  if (!isLoraIdleForPowerDown()) return false;
  SerialLoRa.flush();
  if (!AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin, timeoutMs)) return false;
  // E32 Mode 2 (M1=1, M0=0): RF listening remains possible; UART TX is off.
  Platform::gpioWrite(AppConfig::kLoraMd0Pin, GPIO_PIN_RESET);
  Platform::gpioWrite(AppConfig::kLoraMd1Pin, GPIO_PIN_SET);
  Platform::delayMs(5U);
  if (!AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin, timeoutMs))
  {
    Platform::gpioWrite(AppConfig::kLoraMd1Pin, GPIO_PIN_RESET);
    return false;
  }
  // Keep the UART open: a packet received during the transition must reach
  // the parser and prevent Stop. Stop gates the UART clock automatically.
  return true;
}

bool resumeLoraFromWakeOnRadio(uint32_t timeoutMs)
{
  // AUX may be low while the wake probe is delivered; wait before changing mode.
  if (!AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin, timeoutMs)) return false;
  Platform::gpioWrite(AppConfig::kLoraMd1Pin, GPIO_PIN_RESET);
  Platform::gpioWrite(AppConfig::kLoraMd0Pin, GPIO_PIN_RESET);
  Platform::delayMs(5U);
  return AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin, timeoutMs);
}

bool sendLoraWakeCommand(LoraPayloadType type, const uint8_t* payload, size_t length)
{
#if APP_ROLE == APP_ROLE_LORA_GATEWAY && (APP_ENABLE_SERIAL_CONFIG || APP_LORA_GATEWAY_WOR_TX)
  // WOR transmit is a run-time setting when the serial console is enabled.
  if (!WIOT_ACTIVE_VALUE(APP_LORA_GATEWAY_WOR_TX, gatewayWor))
    return sendLoraFrame(type, AppConfig::kGatewayNodeId, payload, length);
  if (type != LoraPayloadType::Command && type != LoraPayloadType::BroadcastCommand &&
      type != LoraPayloadType::UplinkGrant)
    return false;
  if (!AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin,
                                 AppConfig::kLoraTxCompleteTimeoutMs, radioDelay)) return false;
  // Mode 1 prefixes both the probe and command with the configured WOR
  // preamble. The probe buys time to restore the STM32 clock and UART.
  Platform::gpioWrite(AppConfig::kLoraMd0Pin, GPIO_PIN_SET);
  Platform::gpioWrite(AppConfig::kLoraMd1Pin, GPIO_PIN_RESET);
  radioDelay(5U);
  APP_LOG_INFO("downlink_wake_begin mode=1 probe_then_command bytes=%lu", static_cast<unsigned long>(length));
  const bool probeSent = sendLoraFrame(LoraPayloadType::WakeProbe,
                                      AppConfig::kGatewayNodeId, nullptr, 0U);
  if (probeSent)
  {
    serviceHardwareWatchdog();
    radioDelay(250U);
  }
  const bool sent = probeSent && sendLoraFrame(type, AppConfig::kGatewayNodeId,
                                              payload, length);
  (void)AS32Config::waitForAuxHigh(AppConfig::kLoraAuxPin,
                                   AppConfig::kLoraTxCompleteTimeoutMs, radioDelay);
  Platform::gpioWrite(AppConfig::kLoraMd0Pin, GPIO_PIN_RESET);
  radioDelay(5U);
  APP_LOG_INFO("downlink_wake_complete probe=%u command=%u mode_restored=0 node_execution=unconfirmed",
      static_cast<unsigned>(probeSent), static_cast<unsigned>(sent));
  return sent;
#else
  return sendLoraFrame(type, AppConfig::kGatewayNodeId, payload, length);
#endif
}

void forceLoraPowerDownPins()
{
  Platform::configureOutput(AppConfig::kLoraMd0Pin, GPIO_PIN_SET);
  Platform::configureOutput(AppConfig::kLoraMd1Pin, GPIO_PIN_SET);
  Platform::configureInput(AppConfig::kLoraAuxPin);
  Platform::gpioWrite(AppConfig::kLoraMd0Pin, GPIO_PIN_SET);
  Platform::gpioWrite(AppConfig::kLoraMd1Pin, GPIO_PIN_SET);
}
