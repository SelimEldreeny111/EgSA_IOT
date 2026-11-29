"""Regenerate the CubeIDE modules that are derived from the Arduino firmware.

    python sync_from_arduino.py          # rewrite the generated files
    python sync_from_arduino.py --check  # exit 1 if any generated file is out of date

Each generator copies one Arduino module (Node/IoT_Node_Encrypted/src/...) and
applies a short, asserted list of platform substitutions (include paths, EEPROM,
logging, pins). If the Arduino source changed so that a substitution no longer
matches, the generator stops with an AssertionError instead of guessing. Run the
host parity suite (Tests/host_parity/run_all.ps1) after regenerating.

Generated files: platform/DebugLog, Watchdog, WatchdogResetCounter,
PowerResetCounter, ResetCause, app/SupmeaPeriodAccumulator, storage/NorFlash, TelemetryJournal,
TelemetryArchive, power/PowerManager, RemoteWakeCycle, WorWakeInput,
devices/ValveController, config/RuntimeConfig, SerialConfig, generated/sensor.proto
and its nanopb output sensor.pb.h / generated_sensor.pb.c, comm/GatewayDelivery,
ReplyDiagnostics
(headers in Core/Inc, sources in Core/Src).
"""
import os
import runpy
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import sync_common  # noqa: E402

GENERATORS = ("gen_proto.py", "gen_comm.py", "gen_config.py", "gen_platform.py", "gen_supmea_accumulator.py", "gen_storage.py", "gen_power.py", "gen_valve.py")

sync_common.CHECK = "--check" in sys.argv[1:]
for generator in GENERATORS:
    runpy.run_path(os.path.join(HERE, generator), run_name="__main__")
if sync_common.CHECK:
    if sync_common.DIFFERENCES:
        print("OUT OF DATE (regenerate with sync_from_arduino.py):")
        for path in sync_common.DIFFERENCES:
            print("  " + path)
        sys.exit(1)
    print("Generated modules match the Arduino sources.")
