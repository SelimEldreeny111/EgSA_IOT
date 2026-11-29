/* Port side: the real CubeIDE SupmeaSensor.cpp, FlowMeterManager.cpp,
 * SupmeaPeriodAccumulator.cpp, Rtc.cpp and AppState.cpp against the host HAL
 * fakes; the Modbus master is replaced by the shared script. */
#include "app/AppState.hpp"
#include "app/FlowMeterManager.hpp"
#include "devices/ModbusRtuMaster.hpp"
#include "devices/Rtc.hpp"
#include "supmea_common.h"

ScriptedModbus g_modbus;
extern uint8_t g_fakeFlashImage[8192];
namespace FakeClock { extern uint32_t nowMs; }

static const Platform::GpioPin kUnusedPin{GPIOA, GPIO_PIN_8};
ModbusRtuMaster::ModbusRtuMaster(UART_HandleTypeDef &uart, const Platform::GpioPin &directionPin)
    : uart_(uart), directionPin_(directionPin), lastTransactionMs_(0U) {}
ModbusResult ModbusRtuMaster::readHoldingRegisters(uint8_t, uint16_t address, uint16_t count,
                                                   uint16_t *registers, uint32_t)
{
  static const ModbusResult codes[] = {ModbusResult::Ok, ModbusResult::Timeout, ModbusResult::CrcError,
                                       static_cast<ModbusResult>(0x82U)};
  return codes[g_modbus.read(address, count, registers)];
}
ModbusRtuMaster ModbusBus(huart1, kUnusedPin);
void initFlowMeter() {} // TUF probe: not part of the Supmea comparison

int main(int argc, char **argv)
{
  if (argc >= 2 && std::strcmp(argv[1], "calendar") == 0)
  {
    calendarDigest<CalendarPeriodKeys>([](uint32_t e, CalendarPeriodKeys &k) { return getCalendarPeriodKeys(e, k); });
    return 0;
  }
  if (argc < 3) return 2;
  loadState(argv[1], [](uint32_t i, uint32_t v) { HAL_RTCEx_BKUPWrite(&hrtc, i, v); }, g_fakeFlashImage);
  const std::vector<ScriptSample> samples = loadScript(argv[2]);
  initializeRtc();
  initializeSupmeaFlowMeter();
  for (const ScriptSample &s : samples)
  {
    setRtcEpoch(s.epoch);
    HAL_RTCEx_BKUPWrite(&hrtc, RTC_BKP_DR14, s.trusted ? 0x52544332UL : 0U);
    g_modbus.sample = &s;
    g_modbus.requests = 0U;
    const uint32_t started = FakeClock::nowMs;
    sampleSupmeaFlowMeter();
    g_modbus.delayMs = FakeClock::nowMs - started;
    printMetrics(appState().supmeaFlow);
  }
  saveState(argv[1], [](uint32_t i) { return HAL_RTCEx_BKUPRead(&hrtc, i); }, g_fakeFlashImage);
  return 0;
}
