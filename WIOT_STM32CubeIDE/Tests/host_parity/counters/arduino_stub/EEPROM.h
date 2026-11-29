/* Host model of the STM32duino buffered EEPROM API (stm32_eeprom.c) used by
 * the Arduino reset counters. It shares g_fakeFlashImage with the port's fake
 * FlashEeprom, so both firmwares read and write the same emulated flash. */
#ifndef WIOT_FAKE_STM32DUINO_EEPROM_H
#define WIOT_FAKE_STM32DUINO_EEPROM_H
#include <stdint.h>
#include <string.h>
#define E2END 8191U /* F401xC: FLASH_PAGE_SIZE 8 KB */
extern uint8_t g_fakeFlashImage[E2END + 1U];
extern bool g_fakeFlashFailFlush;
inline uint8_t *fakeArduinoEepromBuffer() { static uint8_t buffer[E2END + 1U]; return buffer; }
inline void eeprom_buffer_fill() { memcpy(fakeArduinoEepromBuffer(), g_fakeFlashImage, E2END + 1U); }
inline uint8_t eeprom_buffered_read_byte(uint32_t pos) { return fakeArduinoEepromBuffer()[pos]; }
inline void eeprom_buffered_write_byte(uint32_t pos, uint8_t value) { fakeArduinoEepromBuffer()[pos] = value; }
inline void eeprom_buffer_flush()
{
  if (!g_fakeFlashFailFlush) memcpy(g_fakeFlashImage, fakeArduinoEepromBuffer(), E2END + 1U);
}
#endif
