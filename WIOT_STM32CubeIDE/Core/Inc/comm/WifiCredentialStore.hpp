#ifndef WIOT_WIFI_CREDENTIAL_STORE_HPP
#define WIOT_WIFI_CREDENTIAL_STORE_HPP

#include <cstddef>
#include <cstdint>

/**
 * Fallback Wi-Fi network in the EEPROM image (Arduino IoT_Node.cpp): a versioned,
 * FNV-checksummed record at address 0 (bytes 0..107 of the 0..111 slot), byte
 * compatible with the Arduino, so a board keeps its fallback across firmwares.
 */
namespace WifiCredentialStore
{
constexpr size_t kSsidMaxLength = 32U;
constexpr size_t kPasswordMaxLength = 64U;

struct Credentials
{
  uint32_t magic;
  uint8_t version;
  char ssid[kSsidMaxLength + 1U];
  char password[kPasswordMaxLength + 1U];
  uint32_t checksum;
};
static_assert(sizeof(Credentials) == 108U, "Wi-Fi credential record layout changed");

/** Valid magic, version, checksum and a non-empty SSID. */
bool load(Credentials &credentials);
bool matches(const Credentials &credentials, const char *ssid, const char *password);
/** Store and verify by read-back; unchanged records are not rewritten. */
bool save(const char *ssid, const char *password);
/** Ask for SSID and password on the debug console (180 s per line, watchdog served). */
bool promptOperator(char *ssid, size_t ssidSize, char *password, size_t passwordSize);
}

#endif
