# Test bench: two LoRa sensor nodes + one Wi-Fi gateway

```
 Node 1 (SensorNode)  ─┐
                       ├─ E32 LoRa 433 MHz ─> Gateway (LoRaGateway) ─ ESP8266 Wi-Fi ─> MQTT broker ─> WIOT server
 Node 2 (SensorNode2) ─┘
```

Three boards, three build configurations, one shared set of private files.

| Board | CubeIDE build configuration | ELF | What makes it different |
|---|---|---|---|
| Node 1 | `SensorNode` | `SensorNode/WIOT_SensorNode.elf` | `APP_ROLE=1`, node ID 1 (default) |
| Node 2 | `SensorNode2` | `SensorNode2/WIOT_SensorNode2.elf` | `APP_ROLE=1`, `APP_NODE_ID=2` |
| Gateway | `LoRaGateway` | `LoRaGateway/WIOT_LoRaGateway.elf` | `APP_ROLE=2`, ESP8266 (default modem) |

CMake builds the same images: `WIOT_SensorNode`, `WIOT_SensorNode2` and `WIOT_LoRaGateway`.

## 1. Private files (once, shared by all three builds)

Do not commit these files; Git ignores them.

1. Copy `Core/Src/config/AppConfig.cpp.example` to `Core/Src/config/AppConfig.cpp` and set:
   - `kWifiSsid`, `kWifiPassword`: the access point the gateway joins (2.4 GHz; the ESP8266 has no 5 GHz).
   - `kMqttServer`: broker host name or IP. The port is fixed at 1883 with no TLS and no username or password, so the broker must accept anonymous clients on 1883.
   - Leave everything else as it is. The nodes ignore the Wi-Fi and broker values; they only need the file to link.
2. Copy `Core/Inc/config/AppSecrets.example.hpp` to `Core/Inc/config/AppSecrets.hpp` and put your 16-byte AES-128 key in `WIOT_AES_KEY_BYTES`.

Then build all three: **Project > Build Configurations > Build Selected... > select all**, or pick each configuration in turn with **Set Active** and build.

## 2. Settings that must match on all three boards and the server

| Setting | Where | Default |
|---|---|---|
| AES-128 key | `AppSecrets.hpp`; server `node_config.json` → `encryption.key_hex` (the same 16 bytes written as 32 hex characters) | none, you set it |
| Company / region | `APP_MQTT_COMPANY` / `APP_MQTT_REGION` in `AppConfig.hpp` | `Company_1` / `Region_1` |
| LoRa frame network ID | `APP_LORA_NETWORK_ID` | `0x4547` |
| E32 radio | preconfigured in each module (the firmware does not write it, `AS32_AUTO_APPLY_CONFIG 0`) | transparent mode, address 0x0000, 433 MHz, air rate 2.4 kbps, UART 9600 8N1 |
| Broker | `kMqttServer` (gateway); server `node_config.json` → `mqtt.broker` | none, you set it |

**Radios.** All three E32 modules need the same channel, air rate and address. If you are not sure they are configured identically, flash each board once with the preprocessor symbol `AS32_AUTO_APPLY_CONFIG=1` added (C and C++ symbols of the configuration). Check that the boot console shows the AS32 configuration summary and `AS32 auto-config enabled.`, then remove the symbol and rebuild. With `AS32_CMD_WRITE_SAVE` (the default) the setting is saved in the module.

## 3. Wiring per board

| | Node 1 and Node 2 | Gateway |
|---|---|---|
| Debug console | USART2 PA2 TX / PA3 RX, 115200 8N1 | same |
| E32 LoRa | USART6 PA11 TX / PA12 RX; PB2 M0, PB1 M1, PC13 AUX | USART1 PA9 TX / PA10 RX; PB2 M0, PB1 M1, PC13 AUX |
| RS485 sensors | USART1 PA9/PA10, PA8 DE, 9600 | not used |
| ESP8266 (ESP-AT firmware, 115200) | not used | USART6 PA11 TX / PA12 RX, PB7 EN, PB8 RST |

Node defaults: TUF flow meter at Modbus address 1, SPI-flash journal and latching valve enabled, NORMAL power profile, FULL debug. A node without a TUF meter still reports Status; its flow values are just marked invalid. Keep the valve coil disconnected until you reach checklist section 8.

## 4. Server

In the server's `node_config.json`, set `mqtt.broker` to the same broker and `encryption.key_hex` to the same key. The server's topics already match:

| Direction | Topic |
|---|---|
| Node 1 Status / replies | `wiot/Company_1/Region_1/1/status` / `.../1/data` |
| Node 2 Status / replies | `wiot/Company_1/Region_1/2/status` / `.../2/data` |
| Command to one node | `wiot/Company_1/Region_1/<node>/cmd` |
| Command to both | `wiot/Company_1/Region_1/broadcast` |

The gateway connects as `wiot-Company_1-Region_1-gw-1`, subscribes to `.../+/cmd` and `.../broadcast`, and sends each command over LoRa to the node whose ID is in it.

## 5. Bring-up order

1. **Gateway first.** Flash it and open its console. It should join Wi-Fi, connect to MQTT and subscribe to both command topics. In FULL debug it then prints `Gateway alive; waiting for LoRa frames. AS32 AUX=HIGH` every 5 s.
2. **Node 1.** Flash and open its console. The boot event must say `boot role=SENSOR node=1`; if it shows the wrong ID, you flashed the wrong configuration. Then wait for `status_ready node=1 ...`. The gateway should log the received frame and publish it to `.../1/status`.
3. **Node 2.** Do the same, looking for `boot role=SENSOR node=2`, `status_ready node=2` and `.../2/status`.
4. **Server.** Both nodes appear in the dashboard under Company_1 / Region_1.

## 6. Two-node tests

| # | Test | Pass when |
|---|---|---|
| T1 | Both nodes running for 10 min | Every Status sequence number from each node reaches the server. A missing one should show up as a `tx_retry` on that node's console, not a silent loss. |
| T2 | GOSTM (or STIME) to node 2 only | Only node 2 runs it and replies on `.../2/data`; node 1's console shows nothing for it. Repeat for node 1. |
| T3 | Broadcast STIME | Both nodes set their RTC and both reply. |
| T4 | SRATE/STRAN with different periods (for example node 1 at 60 s, node 2 at 75 s) | Both acknowledge and report at the new rates. Different periods stop the two nodes from colliding on air every cycle. |
| T5 | Power-cycle the gateway while the nodes run | The nodes retry, then resume. The gateway reconnects to Wi-Fi and MQTT on its own. |
| T6 | Turn off the access point for 2 min, then back on | The gateway reports network retries and recovers without a manual reset (10 failed joins per stage, then a modem reset). |
| T7 | 24 h run (checklist Q7) | Every node's Status reaches the server, commands reach the right node, keepalive holds, and reconnects recover without help. |

**Collisions.** Both nodes default to the same 15 s report period, and both use one transparent channel. If they power up together, they send at the same moments and some fragments need retries. The fragment ACK and retry logic recovers from that, but start the boards a few seconds apart, or do T4 early, to keep the logs clean.

Then continue with `BENCH_TEST_CHECKLIST.md` (sections 1-4 and 9 apply directly to this setup) and record results in its section 12.
