/* Stand-in for Core/Src/devices/ValveController.cpp in tools that test the command
 * and payload paths. The real driver (generated from the Arduino) is exercised by
 * the Arduino's own valve_test.cpp scenarios in run_all.ps1. This behaves like a
 * commissioned valve with the shipped defaults: each command completes. */
#include "devices/ValveController.hpp"
#include "app/AppState.hpp"
void initializeValveSafetyPins() {}
void initializeValveController() {}
bool commandValve(bool open)
{
  appState().nodeStatus = open ? 1U : 0U;
  return true;
}
