/* Drives the REAL CubeIDE GatewayApp.cpp + GatewayMqtt.cpp + EspAtMqttClient.cpp
 * (APP_ROLE=2) against a scripted ESP-AT (ESP8266 AT firmware) emulator. LoRa is
 * stubbed. The checks encode the Arduino gateway <-> server contract:
 *  - QoS 1 subscriptions to .../+/cmd, .../broadcast and .../+/receipt; the session
 *    is ready only after a SUBACK that grants QoS 1 to all three.
 *  - PUBACKs for server messages; delivery events on .../gateway/<id>/event.
 *  - Correlated node replies are republished until the server receipt arrives.
 *  - Command validation, de-duplication, supersession, queue expiry and queue full.
 *  - Heartbeat on .../gateway/<id>/status, MQTT keepalive, reconnect, SUBACK refusal.
 *  - Coordinated LoRa mode (APP_LORA_COORDINATED=1): roster grants, broadcasts refused.
 *  - TLS builds (APP_MQTT_USE_TLS=1): the modem trust setup and the SSL link. */
#include "app/GatewayApp.hpp"
#include "comm/CommandHandler.hpp"
#include "comm/EspAtMqttClient.hpp"
#include "comm/GatewayDelivery.hpp"
#include "comm/PacketCodec.hpp"
#include "config/AppConfig.hpp"
#include "config/AppSecrets.hpp"
#include "platform/Stm32Platform.hpp"
#include "radio/LoraLink.hpp"

#include "AES.h"
#include "pb_decode.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace
{
const std::string kPrefix = "wiot/Company_1/Region_1";
/* Coordinated mode holds MQTT writes (PUBACKs, events, heartbeats) during grant
 * windows (5 s for the silent node 3) as well as while a commanded node may answer. */
constexpr uint32_t kSettleMs = APP_LORA_COORDINATED ? 14000U : 6000U;
constexpr uint32_t kQuickMs = APP_LORA_COORDINATED ? 7000U : 1500U;

/* ------------------------------------------------------------- LoRa stub */
struct SentLora { LoraPayloadType type; std::vector<uint8_t> payload; uint32_t at; };
std::deque<LoraFrame> g_loraRx;
std::vector<SentLora> g_loraTx;
bool g_radioFree = true;
/* Coordinated mode: nodes 1 and 2 answer a grant with a Status; node 3 stays silent. */
bool g_answerGrants = true;

LoraFrame makeFrame(LoraPayloadType type, uint16_t source, const std::vector<uint8_t> &payload)
{
  LoraFrame frame{};
  frame.type = type;
  frame.sourceNodeId = source;
  frame.payloadLength = payload.size();
  std::memcpy(frame.payload, payload.data(), payload.size());
  return frame;
}
}

void initializeLoraLink() {}
void serviceLoraInput() {}
bool isLoraReceiveTransactionActive() { return false; }
bool loraCanStartTransmission() { return g_radioFree; }
bool sendLoraFrame(LoraPayloadType t, uint16_t, const uint8_t *p, size_t n)
{
  g_loraTx.push_back({t, std::vector<uint8_t>(p, p + n), FakeClock::nowMs});
  return true;
}
bool sendLoraWakeCommand(LoraPayloadType t, const uint8_t *p, size_t n)
{
  (void)sendLoraFrame(t, 0U, p, n);
  if (t == LoraPayloadType::UplinkGrant && n == 2U && g_answerGrants)
  {
    const uint16_t node = static_cast<uint16_t>((p[0] << 8) | p[1]);
    if (node == 1U || node == 2U)
      g_loraRx.push_back(makeFrame(LoraPayloadType::StatusTelemetry, node, std::vector<uint8_t>(40, static_cast<uint8_t>(0xE0 + node))));
  }
  return true;
}
bool receiveLoraFrame(LoraFrame &f)
{
  if (g_loraRx.empty()) return false;
  f = g_loraRx.front();
  g_loraRx.pop_front();
  return true;
}
void printLoraFrameSummary(const LoraFrame &, const char *) {}
void printLoraDiagnostics() {}

namespace
{
/* ------------------------------------------------------- ESP-AT emulator */
struct ClientPacket { uint32_t at; std::vector<uint8_t> bytes; };
struct EspEmu
{
  std::string line;
  size_t dataRemaining = 0;
  std::vector<uint8_t> data;
  std::vector<std::string> commands;
  std::vector<ClientPacket> packets; /* every CIPSEND payload (one MQTT packet each) */
  uint8_t subGrant = 1U;             /* QoS granted to every SUBSCRIBE topic */
  bool joinFails = false;            /* the access point rejects CWJAP */
  bool legacyAt = false;             /* Non-OS AT 1.x: no CWMODE_CUR / CWJAP_CUR */
  void respond(const std::string &s) { for (char c : s) SerialAt.rx.push_back(static_cast<uint8_t>(c)); }
  void ipd(const std::vector<uint8_t> &p)
  {
    respond("\r\n+IPD," + std::to_string(p.size()) + ":");
    for (uint8_t b : p) SerialAt.rx.push_back(b);
  }
  void onBytes(const uint8_t *d, size_t n)
  {
    for (size_t i = 0; i < n; ++i)
    {
      if (dataRemaining) { data.push_back(d[i]); if (--dataRemaining == 0) finishData(); continue; }
      if (d[i] == '\n') { handle(line); line.clear(); }
      else if (d[i] != '\r') line += static_cast<char>(d[i]);
    }
  }
  void handle(const std::string &cmd)
  {
    commands.push_back(cmd);
    const bool curForm = cmd.rfind("AT+CWJAP_CUR=", 0) == 0 || cmd.rfind("AT+CWMODE_CUR=", 0) == 0;
    if (legacyAt && curForm) { respond("\r\nERROR\r\n"); return; }
    if (cmd.rfind("AT+CWJAP=", 0) == 0 || cmd.rfind("AT+CWJAP_CUR=", 0) == 0)
    {
      respond(joinFails ? "+CWJAP:1\r\n\r\nFAIL\r\n" : "WIFI CONNECTED\r\nWIFI GOT IP\r\n\r\nOK\r\n");
      return;
    }
    if (cmd.rfind("AT+CIPSTART=", 0) == 0) { respond("CONNECT\r\n\r\nOK\r\n"); return; }
    if (cmd.rfind("AT+CIPSEND=", 0) == 0) { dataRemaining = std::stoul(cmd.substr(11)); data.clear(); respond("\r\nOK\r\n> "); return; }
    respond("\r\nOK\r\n");
  }
  void finishData()
  {
    packets.push_back({FakeClock::nowMs, data});
    respond("\r\nRecv " + std::to_string(data.size()) + " bytes\r\n\r\nSEND OK\r\n");
    const uint8_t type = data[0] >> 4;
    if (type == 1) ipd({0x20, 0x02, 0x00, 0x00}); /* CONNACK accepted */
    if (type == 8)                                /* SUBACK: one grant per requested topic */
    {
      size_t i = 1; while (data[i] & 0x80) ++i; ++i;
      std::vector<uint8_t> ack{0x90, 0x00, data[i], data[i + 1]};
      i += 2;
      while (i + 2 < data.size()) { i += 2 + ((static_cast<size_t>(data[i]) << 8) | data[i + 1]) + 1; ack.push_back(subGrant); }
      ack[1] = static_cast<uint8_t>(ack.size() - 2);
      ipd(ack);
    }
    if (type == 12) ipd({0xD0, 0x00}); /* PINGRESP */
  }
} esp;

size_t headerLength(const std::vector<uint8_t> &p) { size_t i = 1; while (p[i] & 0x80) ++i; return i + 1; }

struct Publish { uint32_t at; uint8_t header; std::string topic; std::vector<uint8_t> payload; };
std::vector<Publish> publishesSince(size_t mark, const std::string &topic = "")
{
  std::vector<Publish> out;
  for (size_t k = mark; k < esp.packets.size(); ++k)
  {
    const auto &p = esp.packets[k].bytes;
    if ((p[0] >> 4) != 3) continue;
    size_t i = headerLength(p);
    const size_t len = (static_cast<size_t>(p[i]) << 8) | p[i + 1];
    Publish pub{esp.packets[k].at, p[0], std::string(reinterpret_cast<const char *>(&p[i + 2]), len), {}};
    i += 2 + len;
    if (((p[0] >> 1) & 3) != 0) i += 2;
    pub.payload.assign(p.begin() + static_cast<long>(i), p.end());
    if (topic.empty() || pub.topic == topic) out.push_back(pub);
  }
  return out;
}
size_t countPackets(size_t mark, uint8_t firstByte)
{
  size_t n = 0;
  for (size_t k = mark; k < esp.packets.size(); ++k) n += esp.packets[k].bytes[0] == firstByte;
  return n;
}
bool pubackSent(size_t mark, uint16_t id)
{
  for (size_t k = mark; k < esp.packets.size(); ++k)
  {
    const auto &p = esp.packets[k].bytes;
    if (p.size() == 4 && p[0] == 0x40 && p[2] == (id >> 8) && p[3] == (id & 0xFF)) return true;
  }
  return false;
}
size_t countAt(const std::string &prefix)
{
  size_t n = 0;
  for (auto &c : esp.commands) n += c.rfind(prefix, 0) == 0;
  return n;
}
std::string lastAt(const std::string &prefix)
{
  std::string last;
  for (auto &c : esp.commands) if (c.rfind(prefix, 0) == 0) last = c;
  return last;
}

std::vector<uint8_t> serverPublish(const std::string &topic, const std::vector<uint8_t> &payload,
                                   uint8_t qos = 1, uint16_t id = 0, bool retain = false)
{
  std::vector<uint8_t> body{static_cast<uint8_t>(topic.size() >> 8), static_cast<uint8_t>(topic.size())};
  body.insert(body.end(), topic.begin(), topic.end());
  if (qos) { body.push_back(static_cast<uint8_t>(id >> 8)); body.push_back(static_cast<uint8_t>(id)); }
  body.insert(body.end(), payload.begin(), payload.end());
  std::vector<uint8_t> p{static_cast<uint8_t>(0x30 | (qos << 1) | (retain ? 1 : 0))};
  size_t rem = body.size();
  do { uint8_t e = rem % 128; rem /= 128; if (rem) e |= 0x80; p.push_back(e); } while (rem);
  p.insert(p.end(), body.begin(), body.end());
  esp.ipd(p);
  return p;
}

/* ---------------------------------------------------------- codec helpers */
template <class T>
std::vector<uint8_t> encrypt(const pb_msgdesc_t *fields, const T &message)
{
  uint8_t out[AppConfig::kCodecBufferSize]{};
  size_t len = 0U;
  (void)encodeEncryptedMessage(fields, &message, out, sizeof(out), len);
  return std::vector<uint8_t>(out, out + len);
}
std::vector<uint8_t> command(uint32_t node, uint32_t cmdId, uint64_t data, uint32_t request)
{
  CMD_Message m = CMD_Message_init_zero;
  m.node_id = node; m.cmd_id = cmdId; m.cmd_data = data; m.request_id = request;
  return encrypt(CMD_Message_fields, m);
}
std::vector<uint8_t> reply(uint32_t node, uint32_t request)
{
  Telemetry t = Telemetry_init_zero;
  t.node_id = node; t.command_ack_request_id = request; t.command_ack_cmd_id = CMD_GET_TELEMETRY;
  t.command_ack_success = request != 0U; t.battery_voltage = 3.6f;
  return encrypt(Telemetry_fields, t);
}
/* Test-side envelope decoder (version, IV, AES-CBC, PKCS#7) for Gateway_Status. */
bool decodeStatus(const std::vector<uint8_t> &p, Gateway_Status &status)
{
  const size_t header = 1U + AppConfig::kIvLength;
  if (p.size() < header + 16U || (p.size() - header) % 16U || p[0] != AppConfig::kProtocolVersion) return false;
  const uint8_t key[16] = WIOT_AES_KEY_BYTES;
  std::vector<uint8_t> plain(p.size() - header);
  uint8_t iv[16];
  std::memcpy(iv, p.data() + 1, sizeof(iv));
  AES aes;
  if (aes.set_key(key, sizeof(key)) != 0U ||
      aes.cbc_decrypt(p.data() + header, plain.data(), static_cast<int>(plain.size() / 16U), iv) != 0U) return false;
  const uint8_t pad = plain.back();
  if (pad == 0U || pad > 16U) return false;
  pb_istream_t stream = pb_istream_from_buffer(plain.data(), plain.size() - pad);
  status = Gateway_Status_init_zero;
  return pb_decode(&stream, Gateway_Status_fields, &status);
}
std::vector<Gateway_Delivery> eventsSince(size_t mark)
{
  std::vector<Gateway_Delivery> out;
  for (auto &pub : publishesSince(mark, kPrefix + "/gateway/1/event"))
  {
    Gateway_Delivery d = Gateway_Delivery_init_zero;
    if (decodeEncryptedGatewayDelivery(pub.payload.data(), pub.payload.size(), d)) out.push_back(d);
  }
  return out;
}
bool hasEvent(const std::vector<Gateway_Delivery> &events, uint32_t request, uint32_t phase)
{
  for (auto &e : events) if (e.request_id == request && e.phase == phase) return true;
  return false;
}
std::string phases(const std::vector<Gateway_Delivery> &events)
{
  std::string s;
  for (auto &e : events) s += std::to_string(e.request_id) + ":" + std::to_string(e.phase) + " ";
  return s.empty() ? "none" : s;
}
size_t loraSent(size_t mark, LoraPayloadType type, const std::vector<uint8_t> &payload)
{
  size_t n = 0;
  for (size_t i = mark; i < g_loraTx.size(); ++i) n += g_loraTx[i].type == type && g_loraTx[i].payload == payload;
  return n;
}
size_t loraCount(size_t mark, LoraPayloadType type)
{
  size_t n = 0;
  for (size_t i = mark; i < g_loraTx.size(); ++i) n += g_loraTx[i].type == type;
  return n;
}
size_t samePayload(const std::vector<Publish> &pubs, const std::vector<uint8_t> &payload)
{
  return static_cast<size_t>(std::count_if(pubs.begin(), pubs.end(), [&](const Publish &p) { return p.payload == payload; }));
}

void run(uint32_t ms, uint32_t step = 100U)
{
  const uint32_t end = FakeClock::nowMs + ms;
  while (static_cast<int32_t>(end - FakeClock::nowMs) > 0)
  {
    GatewayApp::loop();
    FakeClock::nowMs += step;
  }
}

int g_pass = 0, g_fail = 0;
void check(const std::string &n, bool ok, const std::string &d = "")
{
  std::printf("%s %s%s\n", ok ? "PASS" : "FAIL", n.c_str(), d.empty() ? "" : ("  [" + d + "]").c_str());
  (ok ? g_pass : g_fail)++;
}

long indexOfAt(const std::string &prefix, size_t from = 0)
{
  for (size_t i = from; i < esp.commands.size(); ++i)
    if (esp.commands[i].rfind(prefix, 0) == 0) return static_cast<long>(i);
  return -1L;
}

/* Bring-up: cooperative Wi-Fi join, TCP (or TLS), CONNECT with the gateway client ID,
 * QoS 1 subscriptions. A node Status arrives while the modem is still booting. */
const std::vector<uint8_t> kJoinStatus(44, 0x5C);
void checkBringUp()
{
  const uint32_t before = FakeClock::nowMs;
  GatewayApp::setup();
  const uint32_t setupMs = FakeClock::nowMs - before;
  const size_t atDuringSetup = esp.commands.size();
  g_loraRx.push_back(makeFrame(LoraPayloadType::StatusTelemetry, 3, kJoinStatus));
  run(300);
  const bool servedWhileJoining = g_loraRx.empty() && !MqttClient.connected();
  /* Boot (3.1 s) plus, in coordinated mode, the silent node 3's first grant
   * window, which holds the MQTT/Wi-Fi step of the loop as on the Arduino. */
  run(kSettleMs);
  check("setup() returns without waiting for the modem or Wi-Fi (Arduino cooperative join)",
        atDuringSetup == 0 && setupMs < 2000U,
        std::to_string(setupMs) + " ms in setup, " + std::to_string(atDuringSetup) + " AT commands");
  check("LoRa frames are taken while the ESP8266 boots and joins", servedWhileJoining);
  check("gateway completes ESP-AT Wi-Fi/TCP/MQTT bring-up and is ready after the SUBACK",
        MqttClient.ready() && MqttClient.connectionGeneration() == 1U,
        std::to_string(esp.commands.size()) + " AT commands, generation " + std::to_string(MqttClient.connectionGeneration()));
  const long echo = indexOfAt("ATE0"), mode = indexOfAt("AT+CWMODE_CUR=1"), mux = indexOfAt("AT+CIPMUX=0"),
             join = indexOfAt("AT+CWJAP_CUR="), start = indexOfAt("AT+CIPSTART=");
  check("join sequence ATE0, AT+CWMODE_CUR=1, AT+CIPMUX=0 (one link), AT+CWJAP_CUR, then the TCP link",
        echo >= 0 && echo < mode && mode < mux && mux < join && join < start,
        "indexes " + std::to_string(echo) + "," + std::to_string(mode) + "," + std::to_string(mux) + "," +
        std::to_string(join) + "," + std::to_string(start));
  check("Status received during the join is published once MQTT is ready",
        samePayload(publishesSince(0, kPrefix + "/3/status"), kJoinStatus) == 1);
  std::string clientId;
  std::vector<std::pair<std::string, uint8_t>> subs;
  for (auto &cp : esp.packets)
  {
    const auto &p = cp.bytes;
    size_t i = headerLength(p);
    if ((p[0] >> 4) == 1)
    {
      i += 10; /* protocol name, level, flags, keepalive */
      const size_t len = (static_cast<size_t>(p[i]) << 8) | p[i + 1];
      clientId.assign(reinterpret_cast<const char *>(&p[i + 2]), len);
    }
    if ((p[0] >> 4) == 8)
    {
      subs.clear();
      i += 2;
      while (i + 2 < p.size())
      {
        const size_t len = (static_cast<size_t>(p[i]) << 8) | p[i + 1];
        subs.emplace_back(std::string(reinterpret_cast<const char *>(&p[i + 2]), len), p[i + 2 + len]);
        i += 2 + len + 1;
      }
    }
  }
  check("MQTT client ID is <kMqttClientId>-gateway-<APP_GATEWAY_ID> (Arduino)",
        clientId == std::string(kMqttClientId) + "-gateway-1", "client id '" + clientId + "'");
  std::string list;
  for (auto &s : subs) list += s.first + "(qos" + std::to_string(s.second) + ") ";
  check("subscribes to .../+/cmd, .../broadcast and .../+/receipt, all at QoS 1",
        subs.size() == 3 && subs[0].first == kPrefix + "/+/cmd" && subs[1].first == kPrefix + "/broadcast" &&
        subs[2].first == kPrefix + "/+/receipt" && subs[0].second == 1 && subs[1].second == 1 && subs[2].second == 1,
        "subscribed: " + list);
}
}

int main()
{
  std::setvbuf(stdout, nullptr, _IONBF, 0); /* keep the results printed before a crash */
  SerialMon.echoToStdout = std::getenv("GW_TEST_LOG") != nullptr; /* firmware log on stderr */
  SerialAt.onWrite = [](const uint8_t *d, size_t n) { esp.onBytes(d, n); };

#if APP_GATEWAY_MQTT_TLS
  /* ---------------- TLS builds: modem trust setup and the SSL link ---------------- */
#if APP_MQTT_TLS_ESP_LEGACY && !APP_MQTT_TLS_DEDICATED_CA_PROVISIONED
  GatewayApp::setup();
  run(5000);
  check("legacy ESP8266 TLS without the broker-only CA is refused before any connection (Arduino)",
        countAt("AT+CIPSTART") == 0 && !MqttClient.connected(), std::to_string(countAt("AT+CIPSTART")) + " CIPSTART");
#else
  checkBringUp();
#if APP_MQTT_TLS_ESP_LEGACY
  check("legacy ESP8266 TLS: AT+CIPSSLSIZE=4096 and AT+CIPSSLCCONF=2 before the link (Arduino)",
        countAt("AT+CIPSSLSIZE=4096") >= 1 && countAt("AT+CIPSSLCCONF=2") >= 1, lastAt("AT+CIPSSLCCONF"));
#else
  check("ESP-AT TLS: CA verification, common name and SNI set for the broker (single link)",
        lastAt("AT+CIPSSLCCONF") == "AT+CIPSSLCCONF=2,0,0" &&
        lastAt("AT+CIPSSLCCN") == "AT+CIPSSLCCN=\"" + std::string(kMqttServer) + "\"" &&
        lastAt("AT+CIPSSLCSNI") == "AT+CIPSSLCSNI=\"" + std::string(kMqttServer) + "\"",
        lastAt("AT+CIPSSLCCONF") + " | " + lastAt("AT+CIPSSLCCN") + " | " + lastAt("AT+CIPSSLCSNI"));
#endif
  check("TLS link opened as SSL to the broker on port 8883",
        lastAt("AT+CIPSTART") == "AT+CIPSTART=\"SSL\",\"" + std::string(kMqttServer) + "\",8883", lastAt("AT+CIPSTART"));
#endif
  std::printf("GATEWAY SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
  return 0;
#else
  checkBringUp();
  check("plain build opens TCP to the broker on port 1883 without TLS commands",
        lastAt("AT+CIPSTART") == "AT+CIPSTART=\"TCP\",\"" + std::string(kMqttServer) + "\",1883" && countAt("AT+CIPSSL") == 0,
        lastAt("AT+CIPSTART"));
#endif

  /* ---------------- heartbeat ---------------- */
  {
    const auto beats = publishesSince(0, kPrefix + "/gateway/1/status");
    Gateway_Status status = Gateway_Status_init_zero;
    const bool decoded = !beats.empty() && decodeStatus(beats[0].payload, status);
    check("first heartbeat on .../gateway/1/status right after the session is ready (QoS 0, not retained), "
          "counting the Status received during the join",
          beats.size() == 1 && beats[0].header == 0x30 && decoded && status.gateway_id == 1U &&
          status.heartbeat_sequence == 1U && status.heartbeat_interval_seconds == APP_GATEWAY_HEARTBEAT_SECONDS &&
          status.uplink_transport == 1U && status.has_node_uplink && status.received_node_frames >= 1U,
          std::to_string(beats.size()) + " heartbeat(s), sequence " + std::to_string(status.heartbeat_sequence));
  }

  /* ---------------- uplinks ---------------- */
  {
    const size_t mark = esp.packets.size();
    const std::vector<uint8_t> statusBytes(65, 0xAB);
    const std::vector<uint8_t> data = reply(3, 0);
    g_loraRx.push_back(makeFrame(LoraPayloadType::StatusTelemetry, 3, statusBytes));
    g_loraRx.push_back(makeFrame(LoraPayloadType::SystemTelemetry, 3, data));
    run(7000);
    const auto st = publishesSince(mark, kPrefix + "/3/status");
    const auto dt = publishesSince(mark, kPrefix + "/3/data");
    check("node Status published intact to .../3/status (QoS 0)", samePayload(st, statusBytes) == 1 && st[0].header == 0x30,
          std::to_string(samePayload(st, statusBytes)) + " publish(es)");
    check("uncorrelated Telemetry published once to .../3/data (no receipt needed)", samePayload(dt, data) == 1,
          std::to_string(samePayload(dt, data)) + " publish(es) in 7 s");
  }
  {
    const size_t mark = esp.packets.size();
    g_loraRx.push_back(makeFrame(LoraPayloadType::SystemTelemetry, 3, std::vector<uint8_t>(49, 0x5A)));
    g_loraRx.push_back(makeFrame(LoraPayloadType::SystemTelemetry, 3, reply(4, 0)));
    run(2000);
    check("undecodable uplink and node-ID mismatch are dropped (Arduino)", publishesSince(mark, kPrefix + "/3/data").empty() &&
          publishesSince(mark, kPrefix + "/4/data").empty());
  }
  {
    /* A correlated reply is held and republished until the server receipt matches it. */
    const std::vector<uint8_t> held = reply(3, 4242);
    const size_t mark = esp.packets.size();
    g_loraRx.push_back(makeFrame(LoraPayloadType::SystemTelemetry, 3, held));
    run(9000);
    const size_t before = samePayload(publishesSince(mark, kPrefix + "/3/data"), held);
    check("correlated reply republished every 3 s while no server receipt", before >= 2, std::to_string(before) + " publishes in 9 s");
    Gateway_Delivery wrong = Gateway_Delivery_init_zero;
    wrong.node_id = 3; wrong.request_id = 4242; wrong.fingerprint = 1234U; wrong.wire_bytes = held.size(); wrong.phase = ServerPersisted;
    serverPublish(kPrefix + "/3/receipt", encrypt(Gateway_Delivery_fields, wrong), 1, 77);
    run(4000);
    const size_t afterWrong = samePayload(publishesSince(mark, kPrefix + "/3/data"), held);
    check("receipt with another fingerprint does not release the reply", afterWrong > before && pubackSent(mark, 77),
          std::to_string(afterWrong) + " publishes, PUBACK 77 " + (pubackSent(mark, 77) ? "sent" : "missing"));
    Gateway_Delivery proof = wrong;
    proof.fingerprint = frameFingerprint(held.data(), held.size());
    const size_t ackMark = esp.packets.size();
    serverPublish(kPrefix + "/3/receipt", encrypt(Gateway_Delivery_fields, proof), 1, 78);
    run(500);
    const size_t released = esp.packets.size();
    run(10000);
    check("matching server receipt is PUBACKed and releases the reply (no further republish)",
          pubackSent(ackMark, 78) && samePayload(publishesSince(released, kPrefix + "/3/data"), held) == 0);
  }
  {
    const std::vector<uint8_t> lost = reply(3, 5151);
    g_loraRx.push_back(makeFrame(LoraPayloadType::SystemTelemetry, 3, lost));
    run(301000, 1000); /* past the 300 s lifetime; the check window starts after it */
    const size_t mark = esp.packets.size();
    run(20000, 1000);
    check("unconfirmed reply expires after 5 minutes", samePayload(publishesSince(mark, kPrefix + "/3/data"), lost) == 0);
  }
  {
    /* Largest Telemetry the protobuf allows (Arduino history/flash reply). */
    Telemetry t = Telemetry_init_zero;
    t.node_id = 2; t.timestamp = 0xFFFFFFFFFFFFULL; t.sampling_rate = 0xFFFFFFFFU; t.Transmission_rate = 0xFFFFFFFFU;
    t.battery_voltage = 3.3f; t.reserved2 = t.reserved3 = t.active_sensor_count = t.sensor_id = 0xFFFFFFFFU;
    t.flow_rate = t.velocity = t.flow_rate_per_day = t.flow_rate_per_month = t.flow_rate_per_year = 1.25f;
    t.node_status = t.soil_moisture_temp_valid = t.soil_moisture_temp_ec_valid = t.sensor_mask = 0xFFFFFFFFU;
    t.soil_temperature = t.soil_moisture = t.ec_temperature = t.ec_moisture = t.electrical_conductivity = 2.5f;
    t.flow_meter_type = t.flow_period_source = t.flow_period_quality = t.flow_meter_alarm_flags = 0xFFFFFFFFU;
    t.flow_live_valid = t.flow_period_totals_valid = t.flow_cumulative_totals_valid = t.rtc_valid = true;
    t.forward_total_liters = t.reverse_total_liters = 0xFFFFFFFFFFFFFFFFULL; t.net_total_liters = INT64_MIN;
    t.has_secondary_flow_meter = true;
    t.secondary_flow_meter.flow_rate = t.secondary_flow_meter.velocity = 1.5f;
    t.secondary_flow_meter.flow_meter_type = t.secondary_flow_meter.flow_period_source = 0xFFFFFFFFU;
    t.power_mode = t.power_state = t.wake_remaining_seconds = t.wake_request_id = 0xFFFFFFFFU; t.wake_command_ack = true;
    t.command_ack_cmd_id = t.wdt_reset_count = t.power_reset_count = t.sample_sequence = 0xFFFFFFFFU;
    t.has_flash_log = true;
    t.flash_log.state = t.flash_log.jedec_id = t.flash_log.capacity_bytes = t.flash_log.usable_bytes = 0xFFFFFFFFU;
    t.flash_log.used_bytes = t.flash_log.free_bytes = t.flash_log.record_count = t.flash_log.maximum_records = 0xFFFFFFFFU;
    t.flash_log.generation = t.flash_log.latest_sequence = t.flash_log.retention_started_epoch = 0xFFFFFFFFU;
    t.flash_log.next_clear_epoch = t.flash_log.clear_sectors_remaining = t.flash_log.dropped_samples = 0xFFFFFFFFU;
    t.flash_log.corrupt_records = 0xFFFFFFFFU; t.flash_log.busy = t.flash_log.rtc_trusted = true;
    t.has_history = true;
    t.history.generation = t.history.sequence = t.history.index = t.history.total = t.history.day_key = 0xFFFFFFFFU;
    t.history.kind = t.history.phase = t.history.result = 0xFFFFFFFFU; t.history.ack_required = true;
    t.sample_time_valid = t.stored_sample = t.live_fallback = true;
    const std::vector<uint8_t> big = encrypt(Telemetry_fields, t);
    const size_t mark = esp.packets.size();
    g_loraRx.push_back(makeFrame(LoraPayloadType::SystemTelemetry, 2, big));
    run(7000);
    check("largest Telemetry reply (" + std::to_string(big.size()) + " B) published intact to .../2/data",
          big.size() > 400 && samePayload(publishesSince(mark, kPrefix + "/2/data"), big) == 1);
  }

  /* ---------------- downlink commands (QoS 1 from the server) ---------------- */
  run(kSettleMs);
  {
    const std::vector<uint8_t> cmd = command(3, CMD_GET_TELEMETRY, 0, 4300);
    const size_t mark = esp.packets.size(), loraMark = g_loraTx.size();
    serverPublish(kPrefix + "/3/cmd", cmd, 1, 21);
    run(kSettleMs);
    const auto ev = eventsSince(mark);
    check("direct command PUBACKed, sent on LoRa unchanged, queued and dispatched events published",
          pubackSent(mark, 21) && loraSent(loraMark, LoraPayloadType::Command, cmd) == 1 &&
          hasEvent(ev, 4300, GatewayQueued) && hasEvent(ev, 4300, GatewayDispatched), "events " + phases(ev));
    bool eventOk = false;
    for (auto &e : ev)
      if (e.request_id == 4300 && e.phase == GatewayQueued)
        eventOk = e.node_id == 3U && e.wire_bytes == cmd.size() && e.fingerprint == frameFingerprint(cmd.data(), cmd.size());
    check("delivery event carries node, request, wire bytes and fingerprint of the command", eventOk);

    const size_t dupMark = esp.packets.size(), dupLora = g_loraTx.size();
    serverPublish(kPrefix + "/3/cmd", cmd, 1, 22);
    run(kSettleMs);
    check("duplicate command (same wire bytes within 120 s) PUBACKed but not sent again",
          pubackSent(dupMark, 22) && loraCount(dupLora, LoraPayloadType::Command) == 0 && eventsSince(dupMark).empty());
  }
  {
    /* Command, then the node reply within the radio window. */
    const std::vector<uint8_t> cmd = command(3, CMD_GET_TELEMETRY, 0, 4400);
    const std::vector<uint8_t> answer = reply(3, 4400);
    const size_t mark = esp.packets.size(), loraMark = g_loraTx.size();
    serverPublish(kPrefix + "/3/cmd", cmd, 1, 23);
    for (int i = 0; i < 80 && loraSent(loraMark, LoraPayloadType::Command, cmd) == 0; ++i) run(100);
    g_loraRx.push_back(makeFrame(LoraPayloadType::SystemTelemetry, 3, answer));
    run(kQuickMs);
    const auto ev = eventsSince(mark);
    check("node reply to a dispatched command reports reply_queued and is published",
          hasEvent(ev, 4400, GatewayReplyQueued) && samePayload(publishesSince(mark, kPrefix + "/3/data"), answer) >= 1,
          "events " + phases(ev));
    Gateway_Delivery proof = Gateway_Delivery_init_zero;
    proof.node_id = 3; proof.request_id = 4400; proof.fingerprint = frameFingerprint(answer.data(), answer.size());
    proof.wire_bytes = answer.size(); proof.phase = ServerPersisted;
    serverPublish(kPrefix + "/3/receipt", encrypt(Gateway_Delivery_fields, proof), 1, 24);
    run(kSettleMs);
  }
  {
    const std::vector<uint8_t> cmd = command(0, CMD_SYNC_RTC, 1700000000ULL, 4500);
    const size_t mark = esp.packets.size(), loraMark = g_loraTx.size();
    serverPublish(kPrefix + "/broadcast", cmd, 1, 25);
    run(kSettleMs);
    const auto ev = eventsSince(mark);
#if APP_LORA_COORDINATED
    check("coordinated mode refuses broadcasts: not sent, radio_failed event (Arduino)",
          loraCount(loraMark, LoraPayloadType::BroadcastCommand) == 0 && hasEvent(ev, 4500, GatewayRadioFailed), "events " + phases(ev));
#else
    check("broadcast command sent on LoRa as BroadcastCommand, queued and dispatched events",
          loraSent(loraMark, LoraPayloadType::BroadcastCommand, cmd) == 1 && hasEvent(ev, 4500, GatewayQueued) &&
          hasEvent(ev, 4500, GatewayDispatched), "events " + phases(ev));
#endif
  }
  {
    struct Case { std::string topic; std::vector<uint8_t> payload; const char *why; bool event; uint32_t request; };
    const Case cases[] = {
      {kPrefix + "/3/cmd", command(7, CMD_GET_TELEMETRY, 0, 4601), "payload node 7 on topic node 3", true, 4601},
      {kPrefix + "/3/cmd", std::vector<uint8_t>(49, 0x5A), "undecryptable payload", true, 0},
      {kPrefix + "/3/cmd", std::vector<uint8_t>(AppConfig::kCodecBufferSize + 1U, 1), "oversized payload", true, 0},
      {"EgSA/Company_1/3/CMD", command(3, CMD_GET_TELEMETRY, 0, 4602), "retired topic layout", false, 0},
      {"wiot/Company_2/Region_1/3/cmd", command(3, CMD_GET_TELEMETRY, 0, 4603), "another company's topic", false, 0},
    };
    uint16_t id = 30;
    for (const Case &c : cases)
    {
      const size_t mark = esp.packets.size(), loraMark = g_loraTx.size();
      serverPublish(c.topic, c.payload, 1, ++id);
      run(kQuickMs);
      const auto ev = eventsSince(mark);
      const bool sent = loraCount(loraMark, LoraPayloadType::Command) + loraCount(loraMark, LoraPayloadType::BroadcastCommand) != 0;
      const bool ok = !sent && pubackSent(mark, id) && MqttClient.ready() &&
                      (c.event ? hasEvent(ev, c.request, GatewayDecodeFailed) : ev.empty());
      check(std::string("command rejected: ") + c.why + (c.event ? " (decode_failed event)" : " (ignored)"), ok, "events " + phases(ev));
    }
    const size_t mark = esp.packets.size(), loraMark = g_loraTx.size();
    serverPublish(kPrefix + "/3/cmd", command(3, CMD_GET_TELEMETRY, 0, 4604), 1, ++id, true);
    run(kQuickMs);
    check("retained command dropped (cannot affect a new session)", loraCount(loraMark, LoraPayloadType::Command) == 0 &&
          eventsSince(mark).empty());
  }
  {
    /* Two desired-value commands for one node arrive together: the older is superseded. */
    run(kSettleMs);
    const std::vector<uint8_t> older = command(3, CMD_SET_SAMPLING_PERIOD, 60, 5001);
    const std::vector<uint8_t> newer = command(3, CMD_SET_SAMPLING_PERIOD, 120, 5002);
    const size_t mark = esp.packets.size(), loraMark = g_loraTx.size();
    serverPublish(kPrefix + "/3/cmd", older, 1, 51);
    serverPublish(kPrefix + "/3/cmd", newer, 1, 52);
    run(7000);
    const auto ev = eventsSince(mark);
    check("older SET_SAMPLING_PERIOD superseded by the newer one; only the newer goes on LoRa",
          loraSent(loraMark, LoraPayloadType::Command, older) == 0 && loraSent(loraMark, LoraPayloadType::Command, newer) == 1 &&
          hasEvent(ev, 5001, GatewaySuperseded) && hasEvent(ev, 5002, GatewayDispatched), "events " + phases(ev));
  }
  {
    run(kSettleMs);
    g_radioFree = false;
    const size_t mark = esp.packets.size();
    serverPublish(kPrefix + "/3/cmd", command(3, CMD_GET_TELEMETRY, 0, 6001), 1, 61);
    run(62000, 1000);
    const auto ev = eventsSince(mark);
    check("command not sent within 60 s expires with a queue_expired event", hasEvent(ev, 6001, GatewayQueueExpired), "events " + phases(ev));

    const size_t fullMark = esp.packets.size();
    for (uint32_t r = 7001; r <= 7005; ++r) serverPublish(kPrefix + "/3/cmd", command(3, CMD_GET_TELEMETRY, r, r), 1, static_cast<uint16_t>(r - 6900));
    run(300);
    for (uint32_t r = 7006; r <= 7009; ++r) serverPublish(kPrefix + "/3/cmd", command(3, CMD_GET_TELEMETRY, r, r), 1, static_cast<uint16_t>(r - 6900));
    run(2000);
    const auto full = eventsSince(fullMark);
    check("ninth queued command reports queue_full (8-entry queue)", hasEvent(full, 7009, GatewayQueueFull) &&
          hasEvent(full, 7008, GatewayQueued) && MqttClient.ready(), "events " + phases(full));
    run(62000, 1000);
    g_radioFree = true;
    run(kSettleMs);
  }

  /* ---------------- keepalive ---------------- */
  {
    run(kSettleMs);
    const size_t mark = esp.packets.size();
    const size_t starts = countAt("AT+CIPSTART");
    /* Quiet link: no node answers its grant, so only heartbeats (60 s) leave the
     * gateway and at least one 22.5 s gap needs a PINGREQ. */
    g_answerGrants = false;
    run(60000, 1000);
    g_answerGrants = true;
    check("PINGREQ sent after keepalive/2 without client traffic", countPackets(mark, 0xC0) >= 1 && MqttClient.ready());
    const size_t gapMark = esp.packets.size();
    for (int i = 0; i < 15; ++i)
    {
      serverPublish(kPrefix + "/unrelated/topic", std::vector<uint8_t>(8, 1), 0);
      run(10000, 1000);
    }
    uint32_t maxGap = 0, last = esp.packets[gapMark > 0 ? gapMark - 1 : 0].at;
    for (size_t k = gapMark; k < esp.packets.size(); ++k) { maxGap = std::max(maxGap, esp.packets[k].at - last); last = esp.packets[k].at; }
    maxGap = std::max(maxGap, FakeClock::nowMs - last);
    check("client sends a packet at least every keepalive (45 s) while only receiving", maxGap <= 45000U && MqttClient.ready(),
          "longest client silence " + std::to_string(maxGap) + " ms");
    check("PINGRESP answered inside the PINGREQ write keeps the session (no reconnect in 210 s)",
          countAt("AT+CIPSTART") == starts && MqttClient.ready(),
          "CIPSTART " + std::to_string(starts) + " -> " + std::to_string(countAt("AT+CIPSTART")));
  }

  /* ---------------- reconnect ---------------- */
  {
    const size_t mark = esp.packets.size();
    const size_t starts = countAt("AT+CIPSTART");
    const uint32_t generation = MqttClient.connectionGeneration();
    esp.respond("CLOSED\r\n");
    run(kSettleMs);
    Gateway_Status status = Gateway_Status_init_zero;
    const auto beats = publishesSince(mark, kPrefix + "/gateway/1/status");
    const bool fresh = !beats.empty() && decodeStatus(beats.back().payload, status);
    check("TCP CLOSED: new TCP+MQTT session, ready again, connection generation incremented",
          countAt("AT+CIPSTART") == starts + 1 && MqttClient.ready() && MqttClient.connectionGeneration() == generation + 1,
          "CIPSTART " + std::to_string(starts) + " -> " + std::to_string(countAt("AT+CIPSTART")));
    check("a fresh heartbeat follows the reconnect without waiting a full interval", fresh && status.has_node_uplink &&
          status.received_node_frames > 0, std::to_string(beats.size()) + " heartbeat(s)");
  }
  {
    const unsigned resets = FakeGpio::espResetPulses;
    esp.subGrant = 0x80U;
    esp.respond("CLOSED\r\n");
    run(1500);
    const bool refusedNotReady = !MqttClient.ready();
    const size_t mark = esp.packets.size();
    const std::vector<uint8_t> statusBytes(30, 0x3C);
    g_loraRx.push_back(makeFrame(LoraPayloadType::StatusTelemetry, 3, statusBytes));
    run(5000);
    const bool held = samePayload(publishesSince(mark, kPrefix + "/3/status"), statusBytes) == 0;
    check("SUBACK refusing QoS 1: session not ready, modem reset, nothing published",
          refusedNotReady && held && FakeGpio::espResetPulses > resets,
          "modem resets " + std::to_string(FakeGpio::espResetPulses - resets));
    esp.subGrant = 1U;
    run(20000);
    check("after the broker grants QoS 1 again the held Status is published", MqttClient.ready() &&
          samePayload(publishesSince(mark, kPrefix + "/3/status"), statusBytes) == 1);
  }

  /* ---------------- Wi-Fi loss: cooperative rejoin while LoRa is served ---------------- */
  {
    run(kSettleMs);
    const size_t joins = countAt("AT+CWJAP");
    const size_t starts = countAt("AT+CIPSTART");
    esp.joinFails = true;
    esp.respond("WIFI DISCONNECT\r\n");
    run(1000);
    const bool dropped = !MqttClient.ready() && !MqttClient.connected();
    const std::vector<uint8_t> offlineStatus(36, 0x6D);
    const size_t mark = esp.packets.size();
    g_loraRx.push_back(makeFrame(LoraPayloadType::StatusTelemetry, 3, offlineStatus));
    run(12000);
    const bool served = g_loraRx.empty();
    const size_t failedJoins = countAt("AT+CWJAP") - joins;
    esp.joinFails = false;
    run(45000);
    check("WIFI DISCONNECT closes the MQTT session; the rejoin starts after 5 s, no STM32 reset",
          dropped && failedJoins >= 1, std::to_string(failedJoins) + " rejected join(s) in 12 s");
    check("LoRa frames are taken while Wi-Fi is down", served);
    check("after the access point accepts the join: new TCP+MQTT session, held Status published",
          MqttClient.ready() && countAt("AT+CIPSTART") == starts + 1 &&
          samePayload(publishesSince(mark, kPrefix + "/3/status"), offlineStatus) == 1,
          "CIPSTART " + std::to_string(starts) + " -> " + std::to_string(countAt("AT+CIPSTART")));
  }
  {
    /* ESP8266 Non-OS AT 1.x refuses the _CUR forms (Arduino falls back). */
    run(kSettleMs);
    const size_t first = esp.commands.size();
    esp.legacyAt = true;
    MqttClient.requestRecovery("test_legacy_at_firmware");
    run(20000);
    const long modeCur = indexOfAt("AT+CWMODE_CUR=1", first), mode = indexOfAt("AT+CWMODE=1", first);
    const long joinCur = indexOfAt("AT+CWJAP_CUR=", first), join = indexOfAt("AT+CWJAP=", first);
    check("Non-OS AT 1.x: AT+CWMODE=1 and AT+CWJAP= used after the _CUR forms are refused",
          modeCur >= 0 && mode > modeCur && joinCur >= 0 && join > joinCur && MqttClient.ready(),
          "indexes " + std::to_string(modeCur) + "," + std::to_string(mode) + "," + std::to_string(joinCur) + "," + std::to_string(join));
    esp.legacyAt = false;
  }

#if APP_LORA_COORDINATED
  /* ---------------- coordinated LoRa mode: uplink grants ---------------- */
  {
    run(31000, 500);
    const size_t loraMark = g_loraTx.size();
    run(65000, 100);
    std::vector<std::pair<uint32_t, uint16_t>> grants;
    for (size_t i = loraMark; i < g_loraTx.size(); ++i)
      if (g_loraTx[i].type == LoraPayloadType::UplinkGrant && g_loraTx[i].payload.size() == 2)
        grants.emplace_back(g_loraTx[i].at, static_cast<uint16_t>((g_loraTx[i].payload[0] << 8) | g_loraTx[i].payload[1]));
    std::string order;
    bool spacing = true, pacing = true, roster = true;
    for (size_t i = 0; i < grants.size(); ++i)
    {
      order += std::to_string(grants[i].second) + " ";
      roster &= grants[i].second >= 1 && grants[i].second <= 3;
      if (i) spacing &= grants[i].first - grants[i - 1].first >= 1200U;
      for (size_t j = 0; j < i; ++j)
        if (grants[j].second == grants[i].second) pacing &= grants[i].first - grants[j].first >= APP_LORA_GRANT_POLL_MS;
    }
    check("uplink grants rotate through the roster 1,2,3 (2-byte node ID)", grants.size() >= 4 && roster &&
          grants[0].second != grants[1].second, "grant order " + order);
    check("grants are at least 1.2 s apart and each node at most once per APP_LORA_GRANT_POLL_MS", spacing && pacing);
  }
#endif

  check("ESP8266 enabled (PB7 high) and out of reset (PB8 high)", FakeGpio::espEn == 1 && FakeGpio::espRst == 1);
  std::printf("GATEWAY SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
  return 0;
}
