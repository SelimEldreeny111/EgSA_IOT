"""Generate the platform-independent communication modules shared with the
Arduino reference: GatewayDelivery (delivery-proof types and the wire
fingerprint used by the gateway and server) and ReplyDiagnostics (the
reply_data console lines on node and gateway). Include lines only."""
import os
from sync_common import ROOT, emit

A = ROOT + r"\Node\IoT_Node_Encrypted\src\comm"
P = ROOT + r"\WIOT_STM32CubeIDE\Core"
NOTE = "/* Generated from Node/IoT_Node_Encrypted/src/comm/%s (%s). */\n"


def read(name):
    return open(os.path.join(A, name), encoding="utf-8").read()


def rep(s, old, new, count=1):
    assert s.count(old) == count, (old[:80], s.count(old))
    return s.replace(old, new)


def check(text):
    for banned in ('"../', "<Arduino.h>", "HardwareSerial"):
        assert banned not in text, banned
    return text


h = rep(read("GatewayDelivery.h"), '#include "../generated/sensor.pb.h"', '#include "generated/sensor.pb.h"')
emit(P + r"\Inc\comm\GatewayDelivery.hpp", NOTE % ("GatewayDelivery.h", "include line only") + check(h))

h = rep(read("ReplyDiagnostics.h"), '#include "../generated/sensor.pb.h"', '#include "generated/sensor.pb.h"')
emit(P + r"\Inc\comm\ReplyDiagnostics.hpp", NOTE % ("ReplyDiagnostics.h", "include line only") + check(h))
c = read("ReplyDiagnostics.cpp")
c = rep(c, '#include "../platform/DebugLog.h"', '#include "platform/DebugLog.hpp"')
c = rep(c, '#include "ReplyDiagnostics.h"', '#include "comm/ReplyDiagnostics.hpp"\n#include <stdio.h>')
emit(P + r"\Src\comm\ReplyDiagnostics.cpp", NOTE % ("ReplyDiagnostics.cpp", "include lines only") + check(c))
print("comm generated")
