#define APP_LOG_MODULE "HNDA"
#include "platform/DebugLog.hpp"
#include "devices/SoilMoistureTemperatureSensor.hpp"

#include "config/AppConfig.hpp"
#include "devices/ModbusRtuMaster.hpp"
#include "platform/Stm32Platform.hpp"

void initSoilMoistureTemperatureSensor()
{
  APP_DEBUG_PRINTLN("Initializing HNDA moisture/temperature sensor...");
  uint16_t values[2]{};
  const ModbusResult result = ModbusBus.readHoldingRegisters(
      AppConfig::kHndaModbusAddress,
      AppConfig::kSoilMoistureTemperatureTemperatureRegister,
      2U,
      values);
  if (result == ModbusResult::Ok)
  {
    APP_DEBUG_PRINTLN("HNDA sensor OK");
  }
  else
  {
    APP_DEBUG_PRINT("HNDA sensor not found, code=");
    APP_DEBUG_PRINTLN(modbusLogCode(result));
  }
  (void)result;
}

SoilMoistureTemperatureData readSoilMoistureTemperature()
{
  SoilMoistureTemperatureData data{};
  uint16_t values[2]{};
  const ModbusResult result = ModbusBus.readHoldingRegisters(
      AppConfig::kHndaModbusAddress,
      AppConfig::kSoilMoistureTemperatureTemperatureRegister,
      2U,
      values);
  if (result != ModbusResult::Ok)
  {
    APP_DEBUG_PRINT("HNDA sensor read failed, code=");
    APP_DEBUG_PRINTLN(modbusLogCode(result));
    return data;
  }
  data.temperatureC = static_cast<float>(static_cast<int16_t>(values[0])) /
                      AppConfig::kSoilMoistureTemperatureScale;
  data.moisturePercent = static_cast<float>(values[1]) /
                         AppConfig::kSoilMoistureTemperatureScale;
  data.isValid = true;
  return data;
}

void printSoilMoistureTemperatureData(const SoilMoistureTemperatureData &data)
{
  if (!data.isValid)
  {
    APP_LOG_ERROR("ERROR: HNDA sensor read failed");
    return;
  }
  APP_DEBUG_PRINT("HNDA temperature: ");
  APP_DEBUG_PRINT(data.temperatureC);
  APP_DEBUG_PRINTLN(" C");

  APP_DEBUG_PRINT("HNDA moisture: ");
  APP_DEBUG_PRINT(data.moisturePercent);
  APP_DEBUG_PRINTLN(" %");
}
