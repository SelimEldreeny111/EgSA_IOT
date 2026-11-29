#include "platform/FlashEeprom.hpp"

#include "main.h"
#include "platform/Stm32Platform.hpp"

#include <cstring>

namespace FlashEeprom
{
namespace
{
uint8_t g_buffer[kSize] __attribute__((aligned(4)));
constexpr uint32_t kDataSector = FLASH_SECTOR_5;
static_assert(kBaseAddress + kSize - 1U == FLASH_END, "EEPROM image must end at FLASH_END");
}

void fill()
{
  std::memcpy(g_buffer, reinterpret_cast<const void *>(kBaseAddress), kSize);
}

uint8_t readByte(size_t address)
{
  return address < kSize ? g_buffer[address] : 0xFFU;
}

void writeByte(size_t address, uint8_t value)
{
  if (address < kSize) g_buffer[address] = value;
}

bool flush()
{
  // Erasing the 128 KB sector stalls the CPU for up to ~2 s; that is a single
  // bounded operation well inside the 30 s watchdog period.
  Platform::watchdogRefresh();
  bool ok = false;
  if (HAL_FLASH_Unlock() == HAL_OK)
  {
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);
    FLASH_EraseInitTypeDef erase{};
    erase.TypeErase = FLASH_TYPEERASE_SECTORS;
    erase.Sector = kDataSector;
    erase.NbSectors = 1U;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    uint32_t sectorError = 0U;
    if (HAL_FLASHEx_Erase(&erase, &sectorError) == HAL_OK)
    {
      ok = true;
      for (size_t offset = 0U; offset < kSize && ok; offset += 4U)
      {
        uint32_t word;
        std::memcpy(&word, g_buffer + offset, sizeof(word));
        ok = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, kBaseAddress + offset, word) == HAL_OK;
      }
    }
    (void)HAL_FLASH_Lock();
  }
  Platform::watchdogRefresh();
  return ok && std::memcmp(g_buffer, reinterpret_cast<const void *>(kBaseAddress), kSize) == 0;
}
}
