#include "main.h"

#include "app/Application.hpp"
#include "config/AppConfig.hpp"
#include "platform/Watchdog.hpp"
#include "power/PowerManager.hpp"
#include "devices/ValveController.hpp"
#include "platform/Stm32Platform.hpp"
#include "app/AppState.hpp"
#include "config/RuntimeConfig.hpp"
#include "config/SerialConfig.hpp"

ADC_HandleTypeDef hadc1;
RTC_HandleTypeDef hrtc;
UART_HandleTypeDef huart1;
UART_HandleTypeDef huart2;
UART_HandleTypeDef huart6;
SPI_HandleTypeDef hspi1;
bool g_clockUsesHsiFallback = false;
uint32_t g_resetCauseFlags = 0U;

extern "C" void SystemClock_Config(void); // also used after STM32 Stop (power manager)
static void MX_GPIO_Init();
static void MX_ADC1_Init();
static void MX_RTC_Init();
static void MX_USART1_UART_Init();
static void MX_USART2_UART_Init();
static void MX_USART6_UART_Init();
#if APP_ROLE == APP_ROLE_SENSOR_NODE && APP_ENABLE_SPI_FLASH
static void MX_SPI1_Init();
#endif

int main(void)
{
  // Snapshot the reset cause before anything clears it (IWDG, power-on/BOR,
  // pin, software), then clear the sticky flags for the next reset.
  // Copy for the boot banner only; the flags are classified and cleared by
  // initializeHardwareWatchdog() (platform/Watchdog, as on the Arduino).
  g_resetCauseFlags = RCC->CSR;

  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();
  initializeValveSafetyPins(); // TB6612FNG STBY/AIN low before anything else (Arduino setup)
  MX_RTC_Init();
  // Arduino setup() order: snapshot the reset cause and Standby flag, let a
  // committed RTC_PERIODIC/QUEUED sleep request enter Standby before the IWDG
  // (which cannot be stopped) is started, then arm the IWDG and count the
  // reset in the persistent counters.
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk; // microsecond delays use the cycle counter
  DWT->CYCCNT = 0U;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  captureHardwareResetCause();
#if APP_ENABLE_SERIAL_CONFIG
  // Arduino setup(): load the commissioned settings before anything uses them,
  // and offer the console window only after a real reset (not a Standby wake).
  const auto configLoad = RuntimeConfig::load();
  __HAL_RCC_PWR_CLK_ENABLE();
  const bool offerConfigWindow = __HAL_PWR_GET_FLAG(PWR_FLAG_SB) == RESET;
  appState().samplingPeriodMs = RuntimeConfig::active().sampleSeconds * 1000UL;
  appState().transmissionPeriodMs = RuntimeConfig::active().transmitSeconds * 1000UL;
#endif
  powerManagerEarlyBoot();
  initializeHardwareWatchdog();
  serviceHardwareWatchdog(WatchdogStage::Setup);

  MX_ADC1_Init();
  MX_USART1_UART_Init();
  MX_USART2_UART_Init();
  MX_USART6_UART_Init();
#if APP_ROLE == APP_ROLE_SENSOR_NODE && APP_ENABLE_SPI_FLASH
  MX_SPI1_Init();
#endif
  Platform::initializePortsForRole();

  serviceHardwareWatchdog(WatchdogStage::Setup);
#if APP_ENABLE_SERIAL_CONFIG
  SerialConfig::begin(offerConfigWindow, configLoad == RuntimeConfig::LoadResult::Invalid);
#endif
  Application::setup();
  serviceHardwareWatchdog(WatchdogStage::Setup);
  runHardwareWatchdogSelfTest(WatchdogSelfTestPoint::AfterSetup);
  bool mainLoopSelfTestChecked = false;
  while (true)
  {
    // A completed loop iteration is the main watchdog progress checkpoint.
    serviceHardwareWatchdog(WatchdogStage::MainLoop);
    // Arduino loop(): an open configuration session pauses the application.
    if (SerialConfig::service()) continue;
    if (!mainLoopSelfTestChecked)
    {
      mainLoopSelfTestChecked = true;
      runHardwareWatchdogSelfTest(WatchdogSelfTestPoint::MainLoop);
    }
    Application::loop();
  }
}

extern "C" void SystemClock_Config(void)
{
  RCC_OscInitTypeDef oscillator{};
  RCC_ClkInitTypeDef clock{};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE2);

  // Same clock tree as the tested Arduino build (STM32duino BLACKPILL_F401CC):
  // 25 MHz HSE / 25 = 1 MHz, x336 = 336 MHz VCO (F401 limit 192..432 MHz),
  // /4 = 84 MHz SYSCLK. The HSE crystal keeps every UART baud rate accurate.
  oscillator.OscillatorType = RCC_OSCILLATORTYPE_HSE | RCC_OSCILLATORTYPE_LSI;
  oscillator.HSEState = RCC_HSE_ON;
  oscillator.LSIState = RCC_LSI_ON;
  oscillator.PLL.PLLState = RCC_PLL_ON;
  oscillator.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  oscillator.PLL.PLLM = 25U;
  oscillator.PLL.PLLN = 336U;
  oscillator.PLL.PLLP = RCC_PLLP_DIV4;
  oscillator.PLL.PLLQ = 7U;
  if (HAL_RCC_OscConfig(&oscillator) != HAL_OK)
  {
    // Crystal missing or failed: fall back to the HSI with an in-spec PLL
    // (16 MHz / 16 = 1 MHz, x336 = 336 MHz VCO, /4 = 84 MHz) so the board
    // still boots and reports, instead of hanging in Error_Handler.
    oscillator = RCC_OscInitTypeDef{};
    oscillator.OscillatorType = RCC_OSCILLATORTYPE_HSI | RCC_OSCILLATORTYPE_LSI;
    oscillator.HSIState = RCC_HSI_ON;
    oscillator.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    oscillator.LSIState = RCC_LSI_ON;
    oscillator.PLL.PLLState = RCC_PLL_ON;
    oscillator.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    oscillator.PLL.PLLM = 16U;
    oscillator.PLL.PLLN = 336U;
    oscillator.PLL.PLLP = RCC_PLLP_DIV4;
    oscillator.PLL.PLLQ = 7U;
    g_clockUsesHsiFallback = true;
    if (HAL_RCC_OscConfig(&oscillator) != HAL_OK) Error_Handler();
  }

  clock.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  clock.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  clock.AHBCLKDivider = RCC_SYSCLK_DIV1;
  clock.APB1CLKDivider = RCC_HCLK_DIV2;
  clock.APB2CLKDivider = RCC_HCLK_DIV1;
  if (HAL_RCC_ClockConfig(&clock, FLASH_LATENCY_2) != HAL_OK) Error_Handler();

  HAL_SYSTICK_Config(HAL_RCC_GetHCLKFreq() / 1000U);
  HAL_SYSTICK_CLKSourceConfig(SYSTICK_CLKSOURCE_HCLK);
  HAL_NVIC_SetPriority(SysTick_IRQn, TICK_INT_PRIORITY, 0U);
}

static void MX_GPIO_Init()
{
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();

  HAL_GPIO_WritePin(GPIOA, RS485_DE_Pin, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(GPIOB, LORA_MD0_Pin | LORA_MD1_Pin, GPIO_PIN_RESET);

  GPIO_InitTypeDef gpio{};
  gpio.Pin = RS485_DE_Pin;
  gpio.Mode = GPIO_MODE_OUTPUT_PP;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOA, &gpio);

  gpio.Pin = LORA_MD0_Pin | LORA_MD1_Pin;
  HAL_GPIO_Init(GPIOB, &gpio);

  gpio.Pin = LORA_AUX_Pin;
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOC, &gpio);
}

static void MX_ADC1_Init()
{
  hadc1.Instance = ADC1;
  hadc1.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV4;
  hadc1.Init.Resolution = ADC_RESOLUTION_12B;
  hadc1.Init.ScanConvMode = DISABLE;
  hadc1.Init.ContinuousConvMode = DISABLE;
  hadc1.Init.DiscontinuousConvMode = DISABLE;
  hadc1.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
  hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START;
  hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT;
  hadc1.Init.NbrOfConversion = 1U;
  hadc1.Init.DMAContinuousRequests = DISABLE;
  hadc1.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
  if (HAL_ADC_Init(&hadc1) != HAL_OK) Error_Handler();

  ADC_ChannelConfTypeDef channel{};
  channel.Channel = ADC_CHANNEL_0;
  channel.Rank = 1U;
  channel.SamplingTime = ADC_SAMPLETIME_480CYCLES;
  if (HAL_ADC_ConfigChannel(&hadc1, &channel) != HAL_OK) Error_Handler();
}

static void MX_RTC_Init()
{
  RCC_PeriphCLKInitTypeDef peripheralClock{};
  peripheralClock.PeriphClockSelection = RCC_PERIPHCLK_RTC;
  peripheralClock.RTCClockSelection = RCC_RTCCLKSOURCE_LSI;
  if (HAL_RCCEx_PeriphCLKConfig(&peripheralClock) != HAL_OK) Error_Handler();
  __HAL_RCC_RTC_ENABLE();

  hrtc.Instance = RTC;
  hrtc.Init.HourFormat = RTC_HOURFORMAT_24;
  hrtc.Init.AsynchPrediv = 127U;
  hrtc.Init.SynchPrediv = 249U;
  hrtc.Init.OutPut = RTC_OUTPUT_DISABLE;
  hrtc.Init.OutPutPolarity = RTC_OUTPUT_POLARITY_HIGH;
  hrtc.Init.OutPutType = RTC_OUTPUT_TYPE_OPENDRAIN;
  if (HAL_RTC_Init(&hrtc) != HAL_OK) Error_Handler();
}

static void initializeUart(UART_HandleTypeDef &uart, USART_TypeDef *instance, uint32_t baud)
{
  uart.Instance = instance;
  uart.Init.BaudRate = baud;
  uart.Init.WordLength = UART_WORDLENGTH_8B;
  uart.Init.StopBits = UART_STOPBITS_1;
  uart.Init.Parity = UART_PARITY_NONE;
  uart.Init.Mode = UART_MODE_TX_RX;
  uart.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  uart.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&uart) != HAL_OK) Error_Handler();
}

static void MX_USART1_UART_Init() { initializeUart(huart1, USART1, 9600U); }
static void MX_USART2_UART_Init() { initializeUart(huart2, USART2, 115200U); }
static void MX_USART6_UART_Init()
{
#if APP_HAS_IP_UPLINK
  initializeUart(huart6, USART6, AppConfig::kModemBaud); // ESP8266 115200 / SIM800 9600
#else
  initializeUart(huart6, USART6, 9600U); // E32 LoRa
#endif
}

extern "C" void Error_Handler(void)
{
  // Never hang an unattended device: restart instead (the Arduino reaches the
  // same outcome through its IWDG). The reset cause is printed at next boot.
  __disable_irq();
  NVIC_SystemReset();
}

/* SPI1 for the S25FL064L journal: mode 0, MSB first, 8-bit, clock from
 * APP_FLASH_SPI_HZ as STM32duino selects it. CS# is a GPIO driven by the driver. */
#if APP_ROLE == APP_ROLE_SENSOR_NODE && APP_ENABLE_SPI_FLASH
static void MX_SPI1_Init()
{
  HAL_GPIO_WritePin(FLASH_CS_GPIO_Port, FLASH_CS_Pin, GPIO_PIN_SET);
  GPIO_InitTypeDef gpio{};
  gpio.Pin = FLASH_CS_Pin;
  gpio.Mode = GPIO_MODE_OUTPUT_PP;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_HIGH;
  HAL_GPIO_Init(FLASH_CS_GPIO_Port, &gpio);

  hspi1.Instance = SPI1;
  hspi1.Init.Mode = SPI_MODE_MASTER;
  hspi1.Init.Direction = SPI_DIRECTION_2LINES;
  hspi1.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi1.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi1.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi1.Init.NSS = SPI_NSS_SOFT;
  // STM32duino SPISettings: fastest APB2/2..256 divider not above APP_FLASH_SPI_HZ
  // (84 MHz / 32 = 2.625 MHz for the default 4 MHz).
  static const uint32_t prescalers[] = {SPI_BAUDRATEPRESCALER_2, SPI_BAUDRATEPRESCALER_4, SPI_BAUDRATEPRESCALER_8,
                                        SPI_BAUDRATEPRESCALER_16, SPI_BAUDRATEPRESCALER_32, SPI_BAUDRATEPRESCALER_64,
                                        SPI_BAUDRATEPRESCALER_128, SPI_BAUDRATEPRESCALER_256};
  uint32_t divider = 2U;
  size_t index = 0U;
  while (index + 1U < sizeof(prescalers) / sizeof(prescalers[0]) &&
         HAL_RCC_GetPCLK2Freq() / divider > AppConfig::kFlashSpiHz)
  {
    ++index;
    divider *= 2U;
  }
  hspi1.Init.BaudRatePrescaler = prescalers[index];
  hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi1.Init.CRCPolynomial = 10U;
  if (HAL_SPI_Init(&hspi1) != HAL_OK) Error_Handler();
}
#endif
