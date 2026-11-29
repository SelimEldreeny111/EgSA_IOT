# power_shim

Lets the Arduino repository's own power-manager host tests
(`Node/IoT_Node_Encrypted/tests/wor_stop` and `tests/remote_wake`) compile the
**port's** generated `Core/Src/power/PowerManager.cpp` instead of the Arduino
source. The port includes headers by its own names (`config/AppConfig.hpp`,
`platform/ArduinoCompat.hpp`, ...); here those names resolve to empty files or
to thin mappings onto the Arduino test fakes, which the test injects with
`-include fakes/TestAppConfig.h`. Nothing in the scenarios is changed.
