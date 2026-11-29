/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.cpp: HAL handles, pin labels and the
  *                   port's start-up state. Laid out as the STM32CubeMX
  *                   template so a regeneration keeps the USER CODE blocks;
  *                   the pin defines match the labels in WIOT_STM32F401RC.ioc.
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32f4xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */
/* HAL handles defined in main.cpp (main() and the MX_*_Init functions are the
 * port's own: ProjectManager.NoMain=true in the .ioc). */
extern ADC_HandleTypeDef hadc1;
extern RTC_HandleTypeDef hrtc;
extern UART_HandleTypeDef huart1;
extern UART_HandleTypeDef huart2;
extern UART_HandleTypeDef huart6;
extern SPI_HandleTypeDef hspi1;

#ifdef __cplusplus
extern bool g_clockUsesHsiFallback;   /* true when the 25 MHz HSE failed to start */
#endif
extern uint32_t g_resetCauseFlags;    /* RCC->CSR captured at the start of main() */
/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
#define LORA_AUX_Pin GPIO_PIN_13
#define LORA_AUX_GPIO_Port GPIOC
#define BATTERY_ADC_Pin GPIO_PIN_0
#define BATTERY_ADC_GPIO_Port GPIOA
#define FLASH_CS_Pin GPIO_PIN_4
#define FLASH_CS_GPIO_Port GPIOA
#define FLASH_SCK_Pin GPIO_PIN_5
#define FLASH_SCK_GPIO_Port GPIOA
#define FLASH_MISO_Pin GPIO_PIN_6
#define FLASH_MISO_GPIO_Port GPIOA
#define FLASH_MOSI_Pin GPIO_PIN_7
#define FLASH_MOSI_GPIO_Port GPIOA
#define SIM_RST_Pin GPIO_PIN_0
#define SIM_RST_GPIO_Port GPIOB
#define LORA_MD1_Pin GPIO_PIN_1
#define LORA_MD1_GPIO_Port GPIOB
#define LORA_MD0_Pin GPIO_PIN_2
#define LORA_MD0_GPIO_Port GPIOB
#define VALVE_STBY_Pin GPIO_PIN_12
#define VALVE_STBY_GPIO_Port GPIOB
#define VALVE_AIN2_Pin GPIO_PIN_15
#define VALVE_AIN2_GPIO_Port GPIOB
#define RS485_DE_Pin GPIO_PIN_8
#define RS485_DE_GPIO_Port GPIOA
#define ESP_EN_Pin GPIO_PIN_7
#define ESP_EN_GPIO_Port GPIOB
#define ESP_RST_Pin GPIO_PIN_8
#define ESP_RST_GPIO_Port GPIOB
#define VALVE_AIN1_Pin GPIO_PIN_9
#define VALVE_AIN1_GPIO_Port GPIOB

/* USER CODE BEGIN Private defines */
/* The valve pins are driven through AppConfig (kOpenCloseNodeGpio, kValveAin1Pin,
 * kValveAin2Pin); the labels above document them for CubeMX. */
/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
