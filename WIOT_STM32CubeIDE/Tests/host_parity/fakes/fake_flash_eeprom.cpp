/* Host replacement for Core/Src/platform/FlashEeprom.cpp: the 8 KB STM32duino
 * EEPROM image at 0x0803E000 is modelled by g_fakeFlashImage (erased = 0xFF).
 * g_fakeFlashFailFlush makes the erase/program step fail and leave the image
 * unchanged, so the read-back verification paths can be exercised. */
#include "platform/FlashEeprom.hpp"
#include <cstring>

uint8_t g_fakeFlashImage[FlashEeprom::kSize];
bool g_fakeFlashFailFlush = false;
unsigned g_fakeFlashFlushes = 0U;
namespace { struct Erased { Erased() { std::memset(g_fakeFlashImage, 0xFF, sizeof(g_fakeFlashImage)); } } g_erased; }

namespace FlashEeprom
{
static uint8_t g_buffer[kSize];
void fill() { std::memcpy(g_buffer, g_fakeFlashImage, kSize); }
uint8_t readByte(size_t address) { return address < kSize ? g_buffer[address] : 0xFFU; }
void writeByte(size_t address, uint8_t value) { if (address < kSize) g_buffer[address] = value; }
bool flush()
{
  ++g_fakeFlashFlushes;
  if (g_fakeFlashFailFlush) return false;
  std::memcpy(g_fakeFlashImage, g_buffer, kSize);
  return true;
}
}
