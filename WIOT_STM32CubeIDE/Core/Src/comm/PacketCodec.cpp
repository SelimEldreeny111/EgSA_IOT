#define APP_LOG_MODULE "CODEC"
#include "platform/DebugLog.hpp"
#include "comm/PacketCodec.hpp"
#include "comm/ReplyDiagnostics.hpp"

#include "AES.h"
#include "config/AppConfig.hpp"
#include "config/AppSecrets.hpp"
#include "main.h"
#include "pb_decode.h"
#include "pb_encode.h"
#include "platform/Stm32Platform.hpp"

#include <cstring>

namespace
{
AES aes;

const uint8_t aesKey[AppConfig::kAesBlockSize] = WIOT_AES_KEY_BYTES;

uint32_t nextRandomWord()
{
  static uint32_t state = 0U;
  if (state == 0U)
  {
    state = HAL_GetUIDw0() ^ HAL_GetUIDw1() ^ HAL_GetUIDw2() ^
            DWT->CYCCNT ^ (HAL_GetTick() * 0x9E3779B9UL);
    if (state == 0U) state = 0xA5C31F27UL;
  }
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  state += DWT->CYCCNT;
  return state;
}

void generatePacketIv(uint8_t *iv)
{
  for (size_t index = 0U; index < AppConfig::kIvLength; index += 4U)
  {
    const uint32_t word = nextRandomWord();
    iv[index] = static_cast<uint8_t>(word);
    iv[index + 1U] = static_cast<uint8_t>(word >> 8);
    iv[index + 2U] = static_cast<uint8_t>(word >> 16);
    iv[index + 3U] = static_cast<uint8_t>(word >> 24);
  }
}

bool cryptCbc(
    bool encrypt,
    const uint8_t *input,
    size_t length,
    uint8_t *output,
    const uint8_t *iv)
{
  if (length == 0U || (length % AppConfig::kAesBlockSize) != 0U)
  {
    return false;
  }
  uint8_t workingIv[AppConfig::kIvLength];
  std::memcpy(workingIv, iv, sizeof(workingIv));
  if (aes.set_key(aesKey, sizeof(aesKey)) != 0U)
  {
    return false;
  }
  const byte result = encrypt
      ? aes.cbc_encrypt(input, output, static_cast<int>(length / 16U), workingIv)
      : aes.cbc_decrypt(input, output, static_cast<int>(length / 16U), workingIv);
  aes.clean();
  return result == 0U;
}
}

bool encodeEncryptedMessage(
    const pb_msgdesc_t *fields,
    const void *source,
    uint8_t *output,
    size_t outputSize,
    size_t &outputLength)
{
  outputLength = 0U;
  uint8_t encoded[AppConfig::kCodecBufferSize]{};
  pb_ostream_t stream = pb_ostream_from_buffer(encoded, sizeof(encoded));
  if (!pb_encode(&stream, fields, source))
  {
    APP_LOG_ERROR("Encode FAILED");
    return false;
  }

  const size_t padding = AppConfig::kAesBlockSize -
                         (stream.bytes_written % AppConfig::kAesBlockSize);
  const size_t encryptedLength = stream.bytes_written + padding;
  if (encryptedLength > sizeof(encoded))
  {
    APP_DEBUG_PRINTLN("Plain buffer overflow");
    return false;
  }
  if (1U + AppConfig::kIvLength + encryptedLength > outputSize)
  {
    APP_DEBUG_PRINTLN("Output buffer too small");
    return false;
  }
  std::memset(encoded + stream.bytes_written, static_cast<int>(padding), padding);

  uint8_t iv[AppConfig::kIvLength];
  generatePacketIv(iv);
  output[0] = AppConfig::kProtocolVersion;
  std::memcpy(output + 1U, iv, sizeof(iv));
  if (!cryptCbc(true, encoded, encryptedLength,
                output + 1U + AppConfig::kIvLength, iv))
  {
    APP_LOG_ERROR("Encrypt FAILED");
    return false;
  }
  outputLength = 1U + AppConfig::kIvLength + encryptedLength;
#if APP_DEBUG_FULL_ENABLED
  // Arduino: every encoded reply prints its reply_data diagnostics (TX).
  if (fields == Telemetry_fields)
  {
    logReplyData("TX", *static_cast<const Telemetry *>(source), output, outputLength);
  }
#endif
  return true;
}

namespace
{
/** Arduino decodeEncryptedMessage(): unwrap the version/IV/CBC envelope and
 *  decode one protobuf; the same checks, order and messages as the Arduino. */
bool decodeEncryptedMessage(const uint8_t *payload, size_t payloadLength,
                            const pb_msgdesc_t *fields, void *message)
{
  constexpr size_t envelopeHeaderSize = 1U + AppConfig::kIvLength;
  if (payload == nullptr || payloadLength < envelopeHeaderSize + AppConfig::kAesBlockSize ||
      payloadLength > AppConfig::kCodecBufferSize)
  {
    APP_DEBUG_PRINTLN("Invalid encrypted payload length");
    return false;
  }
  if (payload[0] != AppConfig::kProtocolVersion)
  {
    APP_DEBUG_PRINTLN("Unsupported protocol version");
    return false;
  }
  const size_t encryptedLength = payloadLength - envelopeHeaderSize;
  if ((encryptedLength % AppConfig::kAesBlockSize) != 0U)
  {
    APP_DEBUG_PRINTLN("Invalid encrypted block length");
    return false;
  }

  uint8_t decrypted[AppConfig::kCodecBufferSize]{};
  if (!cryptCbc(false, payload + envelopeHeaderSize, encryptedLength, decrypted, payload + 1U))
  {
    APP_DEBUG_PRINTLN("Decrypt FAILED");
    return false;
  }
  const uint8_t padding = decrypted[encryptedLength - 1U];
  if (padding == 0U || padding > AppConfig::kAesBlockSize || padding >= encryptedLength)
  {
    APP_DEBUG_PRINTLN("Invalid padding or empty message body");
    return false;
  }
  const size_t dataLength = encryptedLength - padding;
  for (size_t index = dataLength; index < encryptedLength; ++index)
  {
    if (decrypted[index] != padding)
    {
      APP_DEBUG_PRINTLN("Corrupted padding");
      return false;
    }
  }

  pb_istream_t stream = pb_istream_from_buffer(decrypted, dataLength);
  return pb_decode(&stream, fields, message);
}
}

bool decodeEncryptedCommandPayload(const uint8_t *payload, size_t payloadLength, CMD_Message &command)
{
  command = CMD_Message_init_zero;
  return decodeEncryptedMessage(payload, payloadLength, CMD_Message_fields, &command);
}

bool decodeEncryptedTelemetryPayload(const uint8_t *payload, size_t payloadLength, Telemetry &telemetry)
{
  telemetry = Telemetry_init_zero;
  return decodeEncryptedMessage(payload, payloadLength, Telemetry_fields, &telemetry);
}

bool decodeEncryptedGatewayDelivery(const uint8_t *payload, size_t payloadLength, Gateway_Delivery &proof)
{
  proof = Gateway_Delivery_init_zero;
  return decodeEncryptedMessage(payload, payloadLength, Gateway_Delivery_fields, &proof);
}
