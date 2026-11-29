#ifndef WIOT_FLASH_EEPROM_HPP
#define WIOT_FLASH_EEPROM_HPP

#include <cstddef>
#include <cstdint>

/**
 * Buffered EEPROM emulation with the same layout as the STM32duino EEPROM
 * library used by the Arduino firmware on the STM32F401xC:
 *  - 8 KB image at 0x0803E000 (FLASH_END + 1 - 8 KB),
 *  - committed by erasing flash sector 5 (0x08020000..0x0803FFFF) and
 *    programming 32-bit words.
 * A board moved from the Arduino firmware therefore keeps its records
 * (Wi-Fi fallback 0..111, Supmea 128..183, IWDG counter 192..211,
 * valve 212..231, power counter 232..251). The linker limits the program to
 * the first 128 KB so code can never overlap sector 5.
 */
namespace FlashEeprom
{
constexpr uint32_t kBaseAddress = 0x0803E000UL;
constexpr size_t kSize = 8U * 1024U;

/** Copy the stored image into the RAM buffer. */
void fill();
uint8_t readByte(size_t address);
void writeByte(size_t address, uint8_t value);
/** Erase sector 5 and program the RAM buffer; true if the read-back matches. */
bool flush();
}

#endif
