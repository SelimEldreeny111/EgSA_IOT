#define APP_LOG_MODULE "SONDAS"
#include "platform/DebugLog.hpp"
#include "devices/SoilMoistureTemperatureEcSensor.hpp"

#include "config/AppConfig.hpp"
#include "devices/ModbusRtuMaster.hpp"
#include "platform/Stm32Platform.hpp"

void initSoilMoistureTemperatureEcSensor()
{
  APP_DEBUG_PRINTLN("Initializing Sondas moisture/temperature/EC sensor...");
  uint16_t values[3]{};
  const ModbusResult result = ModbusBus.readHoldingRegisters(
      AppConfig::kSondasModbusAddress,
      AppConfig::kSoilMoistureTemperatureEcTemperatureRegister,
      3U,
      values);
  if (result == ModbusResult::Ok)
  {
    APP_DEBUG_PRINTLN("Sondas sensor OK");
  }
  else
  {
    APP_DEBUG_PRINT("Sondas sensor not found, code=");
    APP_DEBUG_PRINTLN(modbusLogCode(result));
  }
  (void)result;
}

SoilMoistureTemperatureEcData readSoilMoistureTemperatureEc()
{
  SoilMoistureTemperatureEcData data{};
  uint16_t values[3]{};
  const ModbusResult result = ModbusBus.readHoldingRegisters(
      AppConfig::kSondasModbusAddress,
      AppConfig::kSoilMoistureTemperatureEcTemperatureRegister,
      3U,
      values);
  if (result != ModbusResult::Ok)
  {
    APP_DEBUG_PRINT("Sondas sensor read failed, code=");
    APP_DEBUG_PRINTLN(modbusLogCode(result));
    return data;
  }
  data.temperatureC = static_cast<float>(static_cast<int16_t>(values[0])) /
                      AppConfig::kSoilMoistureTemperatureEcTemperatureScale;
  data.moisturePercent = static_cast<float>(values[1]) /
                         AppConfig::kSoilMoistureTemperatureEcMoistureScale;
  data.electricalConductivity = static_cast<float>(values[2]) /
                                AppConfig::kSoilMoistureTemperatureEcScale;
  data.isValid = true;
  return data;
}

void printSoilMoistureTemperatureEcData(const SoilMoistureTemperatureEcData &data)
{
  if (!data.isValid)
  {
    APP_LOG_ERROR("ERROR: Sondas sensor read failed");
    return;
  }
  APP_DEBUG_PRINT("Sondas temperature: ");
  APP_DEBUG_PRINT(data.temperatureC);
  APP_DEBUG_PRINTLN(" C");

  APP_DEBUG_PRINT("Sondas moisture: ");
  APP_DEBUG_PRINT(data.moisturePercent);
  APP_DEBUG_PRINTLN(" %");

  APP_DEBUG_PRINT("Sondas electrical conductivity: ");
  APP_DEBUG_PRINT(data.electricalConductivity);
  APP_DEBUG_PRINTLN(" EC");
}
