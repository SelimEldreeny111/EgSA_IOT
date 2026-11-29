"""Shared paths and output mode for the Arduino -> CubeIDE generators."""
import os

# .../IOT_STMCUBEIDE/WIOT_STM32CubeIDE/Tools/arduino_sync/sync_common.py
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
CHECK = False
DIFFERENCES = []


def emit(path, text):
    """Write a generated file, or in check mode record whether it differs."""
    if CHECK:
        try:
            current = open(path, encoding="utf-8", newline="").read()
        except OSError:
            current = None
        if current != text:
            DIFFERENCES.append(os.path.relpath(path, ROOT))
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="") as out:
        out.write(text)
