/* Defaults for settings added after AppConfig.cpp was created. They are weak, so
 * a definition in the private AppConfig.cpp (copied from AppConfig.cpp.example)
 * replaces them and existing private configurations keep linking unchanged. */
#include "config/AppConfig.hpp"

namespace AppConfig
{
__attribute__((weak)) extern const Platform::GpioPin kSimResetPin{SIM_RST_GPIO_Port, SIM_RST_Pin};
}

__attribute__((weak)) extern const char kApn[] = "YOUR_APN";
__attribute__((weak)) extern const char kNetworkUser[] = "";
__attribute__((weak)) extern const char kNetworkPassword[] = "";
