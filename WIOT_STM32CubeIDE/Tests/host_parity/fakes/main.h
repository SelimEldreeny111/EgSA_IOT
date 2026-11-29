/* Host-test replacement for WIOT_STM32CubeIDE/Core/Inc/main.h.
 * Only the HAL surface used by the compiled application files is provided.
 * RTC conversion semantics replicate STM32F4 HAL v1.8.5 (stm32f4xx_hal_rtc.c):
 * RTC_ByteToBcd2 returns uint8_t, TR mask 0x007F7F7F, DR mask 0x00FFFF3F. */
#ifndef WIOT_MAIN_H
#define WIOT_MAIN_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { GPIO_PIN_RESET = 0, GPIO_PIN_SET = 1 } GPIO_PinState;
typedef struct { uint32_t id; } GPIO_TypeDef;
extern GPIO_TypeDef fakeGPIOA, fakeGPIOB, fakeGPIOC;
#define GPIOA (&fakeGPIOA)
#define GPIOB (&fakeGPIOB)
#define GPIOC (&fakeGPIOC)
#define GPIO_PIN_0  ((uint16_t)0x0001)
#define GPIO_PIN_1  ((uint16_t)0x0002)
#define GPIO_PIN_2  ((uint16_t)0x0004)
#define GPIO_PIN_4  ((uint16_t)0x0010)
#define GPIO_PIN_7  ((uint16_t)0x0080)
#define GPIO_PIN_8  ((uint16_t)0x0100)
#define GPIO_PIN_13 ((uint16_t)0x2000)
#define GPIO_NOPULL 0U
/* GPIO init (SIM800 open-drain reset in EspAtMqttClient.cpp) */
typedef struct { uint32_t Pin, Mode, Pull, Speed, Alternate; } GPIO_InitTypeDef;
#define GPIO_MODE_OUTPUT_OD 0x11U
#define GPIO_SPEED_FREQ_LOW 0U
void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *init);
#define SIM_RST_Pin           GPIO_PIN_0
#define SIM_RST_GPIO_Port     GPIOB
typedef enum { HAL_OK = 0, HAL_ERROR = 1, HAL_BUSY = 2, HAL_TIMEOUT = 3 } HAL_StatusTypeDef;
uint32_t HAL_GetTick(void);
uint32_t HAL_GetUIDw0(void);
uint32_t HAL_GetUIDw1(void);
uint32_t HAL_GetUIDw2(void);
typedef struct { volatile uint32_t CTRL; volatile uint32_t CYCCNT; } DWT_Type;
extern DWT_Type fakeDWT;
#define DWT (&fakeDWT)
#define DWT_CTRL_CYCCNTENA_Msk 1U
/* RTC */
typedef struct { uint8_t Hours, Minutes, Seconds, TimeFormat; uint32_t SubSeconds, SecondFraction, DayLightSaving, StoreOperation; } RTC_TimeTypeDef;
typedef struct { uint8_t WeekDay, Month, Date, Year; } RTC_DateTypeDef;
typedef struct { uint32_t TR, DR, ISR, CR; } FakeRtcRegs;
#define RTC_ISR_INITS 0x00000010U
typedef struct { FakeRtcRegs *Instance; } RTC_HandleTypeDef;
extern RTC_HandleTypeDef hrtc;
#define RTC_FORMAT_BIN 0U
#define RTC_DAYLIGHTSAVING_NONE 0U
#define RTC_STOREOPERATION_RESET 0U
#define RTC_BKP_DR0 0U
#define RTC_BKP_DR13 13U
#define RTC_BKP_DR14 14U
#define RTC_BKP_DR15 15U
#define RTC_BKP_DR16 16U
#define RTC_BKP_DR17 17U
#define RTC_BKP_DR18 18U
#define RTC_BKP_DR19 19U
HAL_StatusTypeDef HAL_RTC_SetTime(RTC_HandleTypeDef *h, RTC_TimeTypeDef *t, uint32_t f);
HAL_StatusTypeDef HAL_RTC_GetTime(RTC_HandleTypeDef *h, RTC_TimeTypeDef *t, uint32_t f);
HAL_StatusTypeDef HAL_RTC_SetDate(RTC_HandleTypeDef *h, RTC_DateTypeDef *d, uint32_t f);
HAL_StatusTypeDef HAL_RTC_GetDate(RTC_HandleTypeDef *h, RTC_DateTypeDef *d, uint32_t f);
uint32_t HAL_RTCEx_BKUPRead(RTC_HandleTypeDef *h, uint32_t reg);
void HAL_RTCEx_BKUPWrite(RTC_HandleTypeDef *h, uint32_t reg, uint32_t value);
void HAL_PWR_EnableBkUpAccess(void);
void HAL_PWR_DisableBkUpAccess(void);
/* RTC Alarm A (Rtc.cpp scheduleRtcWakeAlarm/cancelRtcWakeAlarm) */
#define RTC_CR_ALRAE 0x00000100U
#define RTC_ALARM_A 0x00000100U
#define RTC_ALARMMASK_NONE 0U
#define RTC_ALARMSUBSECONDMASK_ALL 0U
#define RTC_ALARMDATEWEEKDAYSEL_DATE 0U
#define RTC_FLAG_ALRAF 0x00000100U
typedef struct { RTC_TimeTypeDef AlarmTime; uint32_t AlarmMask, AlarmSubSecondMask, AlarmDateWeekDaySel; uint8_t AlarmDateWeekDay; uint32_t Alarm; } RTC_AlarmTypeDef;
HAL_StatusTypeDef HAL_RTC_SetAlarm_IT(RTC_HandleTypeDef *h, RTC_AlarmTypeDef *a, uint32_t format);
HAL_StatusTypeDef HAL_RTC_DeactivateAlarm(RTC_HandleTypeDef *h, uint32_t alarm);
#define __HAL_RTC_ALARM_CLEAR_FLAG(h, f) ((void)(h), (void)(f))
#define __HAL_RTC_ALARM_EXTI_CLEAR_FLAG() ((void)0)
typedef enum { RTC_Alarm_IRQn = 41 } IRQn_Type;
#define HAL_NVIC_SetPriority(irq, pre, sub) ((void)(irq), (void)(pre), (void)(sub))
#define HAL_NVIC_EnableIRQ(irq) ((void)(irq))
/* PWR / backup domain (power manager, NORMAL profile) */
typedef struct { volatile uint32_t CR, CSR; } FakePwrRegs;
extern FakePwrRegs fakePWR;
#define PWR (&fakePWR)
#define PWR_CR_DBP 0x00000100U
#define __HAL_RCC_PWR_CLK_ENABLE() ((void)0)
#define __HAL_RCC_RTC_ENABLE() ((void)0)
extern FakeRtcRegs fakeRtcRegs;
#define RTC (&fakeRtcRegs)
/* ADC */
typedef struct { int id; } ADC_HandleTypeDef;
extern ADC_HandleTypeDef hadc1;
HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef *h);
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef *h, uint32_t timeout);
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef *h);
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef *h);
extern uint32_t g_fakeAdcValue;
/* UART handles exist only as identities in host tests. */
typedef struct { int id; } UART_HandleTypeDef;
extern UART_HandleTypeDef huart1, huart2, huart6;
void Error_Handler(void);
void NVIC_SystemReset(void);
/* Cortex-M interrupt mask and TIM10 registers (platform/ArduinoCompat.hpp declarations only). */
static inline void __disable_irq(void) {}
static inline void __enable_irq(void) {}
typedef struct { volatile uint32_t CR1, DIER, SR, EGR, CNT, PSC, ARR; } TIM_TypeDef;
/* SPI1 + CS# for the S25FL064L journal (real driver: Core/Src/storage/S25Fl064l.cpp). */
typedef struct { int id; } SPI_HandleTypeDef;
extern SPI_HandleTypeDef hspi1;
HAL_StatusTypeDef HAL_SPI_TransmitReceive(SPI_HandleTypeDef *h, uint8_t *tx, uint8_t *rx, uint16_t size, uint32_t timeout);
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state);
#define FLASH_CS_Pin          GPIO_PIN_4
#define FLASH_CS_GPIO_Port    GPIOA
/* RCC_CSR reset flags (stm32f401xc.h) */
#define RCC_CSR_BORRSTF  (1UL << 25)
#define RCC_CSR_PINRSTF  (1UL << 26)
#define RCC_CSR_PORRSTF  (1UL << 27)
#define RCC_CSR_SFTRSTF  (1UL << 28)
#define RCC_CSR_IWDGRSTF (1UL << 29)
#define RCC_CSR_WWDGRSTF (1UL << 30)
#define RCC_CSR_LPWRRSTF (1UL << 31)
extern uint32_t g_resetCauseFlags;
/* RCC/PWR reset-cause registers for the generated platform/Watchdog.cpp. */
typedef struct { volatile uint32_t CSR; } FakeRccRegs;
extern FakeRccRegs fakeRCC;
#define RCC (&fakeRCC)
#define RCC_CSR_RMVF (1UL << 24)
#define __HAL_RCC_CLEAR_RESET_FLAGS() (fakeRCC.CSR &= 0x00FFFFFFUL)
#define PWR_FLAG_SB 0x00000002U
#define __HAL_PWR_GET_FLAG(f) (((fakePWR.CSR & (f)) == (f)) ? 1U : 0U)
#ifndef RESET
#define RESET 0U
#endif
static inline void __WFI(void) {}
static inline void __NOP(void) {}
#ifdef __cplusplus
extern bool g_clockUsesHsiFallback;
#endif
/* Pins copied from the real Core/Inc/main.h */
#define RS485_DE_Pin          GPIO_PIN_8
#define RS485_DE_GPIO_Port    GPIOA
#define LORA_MD1_Pin          GPIO_PIN_1
#define LORA_MD1_GPIO_Port    GPIOB
#define LORA_MD0_Pin          GPIO_PIN_2
#define LORA_MD0_GPIO_Port    GPIOB
#define LORA_AUX_Pin          GPIO_PIN_13
#define LORA_AUX_GPIO_Port    GPIOC
#define BATTERY_ADC_Pin       GPIO_PIN_0
#define BATTERY_ADC_GPIO_Port GPIOA
#define ESP_EN_Pin            GPIO_PIN_7
#define ESP_EN_GPIO_Port      GPIOB
#define ESP_RST_Pin           GPIO_PIN_8
#define ESP_RST_GPIO_Port     GPIOB
#ifdef __cplusplus
}
#endif
#endif
