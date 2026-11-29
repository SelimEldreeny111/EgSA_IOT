"""Copy the protobuf schema and its nanopb output (same nanopb 0.4.9.1) from the
Arduino reference. Only the include lines differ: the port builds nanopb from
Middlewares/Third_Party/nanopb and keeps sensor.pb.c at Core/Src/generated_sensor.pb.c."""
import os
from sync_common import ROOT, emit

A = ROOT + r"\Node\IoT_Node_Encrypted\src\generated"
P = ROOT + r"\WIOT_STM32CubeIDE\Core"


def read(name):
    return open(os.path.join(A, name), encoding="utf-8", newline="").read()


def rep(s, old, new, count=1):
    assert s.count(old) == count, (old[:80], s.count(old))
    return s.replace(old, new)


emit(P + r"\Inc\generated\sensor.proto", read("sensor.proto"))
h = rep(read("sensor.pb.h"), '#include "../third_party/nanopb/pb.h"', '#include "pb.h"')
emit(P + r"\Inc\generated\sensor.pb.h", h)
c = rep(read("sensor.pb.c"), '#include "sensor.pb.h"', '#include "generated/sensor.pb.h"')
emit(P + r"\Src\generated_sensor.pb.c", c)
print("proto generated")
