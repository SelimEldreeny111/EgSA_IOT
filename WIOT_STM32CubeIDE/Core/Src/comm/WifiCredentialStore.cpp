/* Port of the Arduino Wi-Fi fallback store and operator prompt (src/app/IoT_Node.cpp
 * StoredWifiCredentials, loadSavedWifiCredentials, saveWifiCredentials,
 * readSerialLine, promptForWifiCredentials). */
#define APP_LOG_MODULE "BOOT"
#include "platform/DebugLog.hpp"
#include "comm/WifiCredentialStore.hpp"

#include "config/AppConfig.hpp"
#include "platform/FlashEeprom.hpp"
#include "platform/Stm32Platform.hpp"

#include <cstring>

namespace WifiCredentialStore
{
namespace
{
constexpr uint32_t kMagic = 0x57494649UL; // "WIFI"
constexpr uint8_t kVersion = 1U;
constexpr uint32_t kSerialInputTimeoutMs = 180000UL;

uint32_t checksum(const Credentials &credentials)
{
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&credentials);
  const size_t length = sizeof(Credentials) - sizeof(credentials.checksum);
  uint32_t hash = 2166136261UL;
  for (size_t i = 0; i < length; ++i)
  {
    hash ^= bytes[i];
    hash *= 16777619UL;
  }
  return hash;
}

void readRecord(Credentials &credentials)
{
  uint8_t *bytes = reinterpret_cast<uint8_t *>(&credentials);
  FlashEeprom::fill();
  for (size_t i = 0; i < sizeof(credentials); ++i)
    bytes[i] = FlashEeprom::readByte(AppConfig::kWifiCredentialEepromAddress + i);
}

[[gnu::unused]] bool readLine(char *buffer, size_t bufferSize, uint32_t timeoutMs, bool allowEmpty)
{
  if (buffer == nullptr || bufferSize == 0U) return false;
  size_t index = 0U;
  const uint32_t start = Platform::millis();
  buffer[0] = '\0';
  while (Platform::millis() - start < timeoutMs)
  {
    while (SerialMon.available() > 0)
    {
      const char c = static_cast<char>(SerialMon.read());
      if (c == '\r' || c == '\n')
      {
        buffer[index] = '\0';
        if (index > 0U || allowEmpty) return true;
        continue; // ignore the LF of a CRLF pair before any text
      }
      if (index < bufferSize - 1U) buffer[index++] = c;
    }
    Platform::watchdogRefresh();
    Platform::delayMs(10U);
  }
  buffer[index] = '\0';
  return allowEmpty || index > 0U;
}
}

bool load(Credentials &credentials)
{
  if (!AppConfig::kEnableWifiCredentialStore) return false;
  readRecord(credentials);
  if (credentials.magic != kMagic || credentials.version != kVersion ||
      credentials.checksum != checksum(credentials) || credentials.ssid[0] == '\0')
    return false;
  credentials.ssid[kSsidMaxLength] = '\0';
  credentials.password[kPasswordMaxLength] = '\0';
  return true;
}

bool matches(const Credentials &credentials, const char *ssid, const char *password)
{
  return std::strcmp(credentials.ssid, ssid) == 0 && std::strcmp(credentials.password, password) == 0;
}

bool save(const char *ssid, const char *password)
{
  if (!AppConfig::kEnableWifiCredentialStore)
  {
    APP_DEBUG_PRINTLN("WiFi credential storage disabled; using configured credentials for this boot.");
    return false;
  }
  if (ssid == nullptr || password == nullptr || std::strlen(ssid) == 0U ||
      std::strlen(ssid) > kSsidMaxLength || std::strlen(password) > kPasswordMaxLength)
    return false;
  Credentials saved{};
  if (load(saved) && matches(saved, ssid, password)) return true;

  Credentials record{};
  record.magic = kMagic;
  record.version = kVersion;
  std::strncpy(record.ssid, ssid, kSsidMaxLength);
  std::strncpy(record.password, password, kPasswordMaxLength);
  record.checksum = checksum(record);
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&record);
  FlashEeprom::fill(); // keep every other record of the shared image
  for (size_t i = 0; i < sizeof(record); ++i)
    FlashEeprom::writeByte(AppConfig::kWifiCredentialEepromAddress + i, bytes[i]);
  (void)FlashEeprom::flush();

  Credentials verified{};
  readRecord(verified);
  const bool ok = verified.magic == kMagic && verified.version == kVersion &&
                  verified.checksum == checksum(verified) && matches(verified, ssid, password);
  if (ok) APP_DEBUG_PRINTLN("WiFi credentials saved and verified in flash.");
  else APP_LOG_ERROR("WiFi credential flash verification FAILED.");
  return ok;
}

bool promptOperator(char *ssid, size_t ssidSize, char *password, size_t passwordSize)
{
#if !APP_DEBUG_FULL_ENABLED
  // As the Arduino: the console prompt exists only in FULL debug builds.
  (void)ssid; (void)ssidSize; (void)password; (void)passwordSize;
  return false;
#else
  APP_DEBUG_PRINTLN();
  APP_DEBUG_PRINTLN("Configured and saved fallback WiFi networks are not connected.");
  APP_DEBUG_PRINTLN("Enter new fallback WiFi credentials in the serial monitor.");
  APP_DEBUG_PRINTLN("Credentials are stored in flash only after a successful connection.");
  APP_DEBUG_PRINT("SSID (max ");
  APP_DEBUG_PRINT(static_cast<unsigned>(kSsidMaxLength));
  APP_DEBUG_PRINTLN(" chars):");
  if (!readLine(ssid, ssidSize, kSerialInputTimeoutMs, false))
  {
    APP_DEBUG_PRINTLN("No SSID entered before timeout.");
    return false;
  }
  if (std::strlen(ssid) > kSsidMaxLength)
  {
    APP_DEBUG_PRINTLN("SSID is too long.");
    return false;
  }
  APP_DEBUG_PRINT("Password (max ");
  APP_DEBUG_PRINT(static_cast<unsigned>(kPasswordMaxLength));
  APP_DEBUG_PRINTLN(" chars, send blank line for open WiFi):");
  (void)readLine(password, passwordSize, kSerialInputTimeoutMs, true);
  if (std::strlen(password) > kPasswordMaxLength)
  {
    APP_DEBUG_PRINTLN("Password is too long.");
    return false;
  }
  return true;
#endif
}
}
