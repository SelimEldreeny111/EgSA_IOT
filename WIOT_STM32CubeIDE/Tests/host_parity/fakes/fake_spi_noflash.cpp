/* SPI1 with no flash fitted: every byte reads 0xFF, so the real S25FL064L driver
 * reports an unknown JEDEC ID and the journal stays "Missing", exactly like a
 * board without the chip. Used by tools that are not testing the journal. */
#include "main.h"
SPI_HandleTypeDef hspi1{1};
extern "C" HAL_StatusTypeDef HAL_SPI_TransmitReceive(SPI_HandleTypeDef *, uint8_t *, uint8_t *rx, uint16_t size, uint32_t)
{
  for (uint16_t i = 0; i < size; ++i) rx[i] = 0xFFU;
  return HAL_OK;
}
extern "C" void HAL_GPIO_WritePin(GPIO_TypeDef *, uint16_t, GPIO_PinState) {}
