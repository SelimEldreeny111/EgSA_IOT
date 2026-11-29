/* Direct-MQTT sensor node (APP_UPLINK=1): the REAL MqttNode.cpp, EspAtMqttClient.cpp,
 * WifiCredentialStore.cpp, CommandHandler.cpp and TelemetryPayload.cpp against a
 * scripted modem: ESP8266 ESP-AT, or SIM800L when built with -DUSE_SIM800.
 * Every frame the node publishes is printed as "FRAME <topic> <hex>" so that
 * mqtt_node_e2e.py can decode it with the server's own modules. */
#include "app/AppState.hpp"
#include "comm/CommandHandler.hpp"
#include "comm/EspAtMqttClient.hpp"
#include "comm/MqttNode.hpp"
#include "comm/PacketCodec.hpp"
#include "comm/WifiCredentialStore.hpp"
#include "config/AppConfig.hpp"
#include "platform/Stm32Platform.hpp"
#include "platform/Watchdog.hpp"
#include "storage/TelemetryArchive.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

/* ------------------------------------------------------------ modem emulator */
struct ModemEmu {
  std::string line;
  size_t dataRemaining = 0;
  std::vector<uint8_t> data;
  std::vector<std::string> commands;
  std::vector<std::vector<uint8_t>> mqttPackets; // every CIPSEND payload
  std::string acceptSsid;                        // ESP: only this SSID joins ("" = any)
  int failCipstart = 0;                          // fail this many CIPSTART attempts
  std::string ignore;                            // never answer commands starting with this
  void respond(const std::string &s) { for (char c : s) SerialAt.rx.push_back(static_cast<uint8_t>(c)); }
  void ipd(const std::vector<uint8_t> &p) { respond("\r\n+IPD," + std::to_string(p.size()) + ":"); for (uint8_t b : p) SerialAt.rx.push_back(b); }
  void onBytes(const uint8_t *d, size_t n)
  {
    for (size_t i = 0; i < n; ++i)
    {
      if (dataRemaining) { data.push_back(d[i]); if (--dataRemaining == 0) finishData(); continue; }
      if (d[i] == '\n') { handle(line); line.clear(); }
      else if (d[i] != '\r') line += static_cast<char>(d[i]);
    }
  }
  bool startsWith(const std::string &c, const char *p) { return c.rfind(p, 0) == 0; }
  void handle(const std::string &cmd)
  {
    commands.push_back(cmd);
    if (!ignore.empty() && startsWith(cmd, ignore.c_str())) return; // a stuck modem
    if (startsWith(cmd, "AT+CIPSEND=")) { dataRemaining = std::stoul(cmd.substr(11)); data.clear(); respond("\r\n> "); return; }
#if defined(USE_SIM800)
    if (cmd == "AT+CREG?") { respond("\r\n+CREG: 0,1\r\n\r\nOK\r\n"); return; }
    if (cmd == "AT+CGATT?") { respond("\r\n+CGATT: 1\r\n\r\nOK\r\n"); return; }
    if (cmd == "AT+CIPSHUT") { respond("\r\nSHUT OK\r\n"); return; }
    if (cmd == "AT+CIFSR") { respond("\r\n10.64.12.7\r\n"); return; }
    if (cmd == "AT+CIPCLOSE") { respond("\r\nCLOSE OK\r\n"); return; }
    if (startsWith(cmd, "AT+CIPSTART=")) {
      if (failCipstart > 0) { --failCipstart; respond("\r\nOK\r\n\r\nCONNECT FAIL\r\n"); return; }
      respond("\r\nOK\r\n\r\nCONNECT OK\r\n"); return;
    }
#else
    if (startsWith(cmd, "AT+CWJAP=")) {
      const std::string ssid = cmd.substr(10, cmd.find('"', 10) - 10);
      if (acceptSsid.empty() || ssid == acceptSsid) respond("WIFI CONNECTED\r\nWIFI GOT IP\r\n\r\nOK\r\n");
      else respond("+CWJAP:1\r\n\r\nFAIL\r\n");
      return;
    }
    if (startsWith(cmd, "AT+CIPSTART=")) {
      if (failCipstart > 0) { --failCipstart; respond("\r\nERROR\r\n"); return; }
      respond("CONNECT\r\n\r\nOK\r\n"); return;
    }
#endif
    respond("\r\nOK\r\n");
  }
  void finishData()
  {
    mqttPackets.push_back(data);
    respond("\r\nSEND OK\r\n");
    const uint8_t type = data[0] >> 4;
    if (type == 1) ipd({0x20, 0x02, 0x00, 0x00});                // CONNACK accepted
    if (type == 8) ipd({0x90, 0x04, data[2], data[3], 0x00, 0x00}); // SUBACK
    if (type == 12) ipd({0xD0, 0x00});                           // PINGRESP
  }
  bool sent(const char *prefix) const { for (auto &c : commands) if (c.rfind(prefix, 0) == 0) return true; return false; }
} modem;

static std::vector<uint8_t> mqttPublish(const std::string &topic, const std::vector<uint8_t> &payload)
{
  std::vector<uint8_t> body{static_cast<uint8_t>(topic.size() >> 8), static_cast<uint8_t>(topic.size())};
  body.insert(body.end(), topic.begin(), topic.end());
  body.insert(body.end(), payload.begin(), payload.end());
  std::vector<uint8_t> p{0x30}; size_t rem = body.size();
  do { uint8_t e = rem % 128; rem /= 128; if (rem) e |= 0x80; p.push_back(e); } while (rem);
  p.insert(p.end(), body.begin(), body.end());
  return p;
}
static size_t headerEnd(const std::vector<uint8_t> &p) { size_t i = 1; while (p[i] & 0x80) ++i; return i + 1; }
static std::string publishTopic(const std::vector<uint8_t> &p)
{
  const size_t i = headerEnd(p); const size_t len = (static_cast<size_t>(p[i]) << 8) | p[i + 1];
  return std::string(reinterpret_cast<const char *>(&p[i + 2]), len);
}
static std::vector<uint8_t> publishPayload(const std::vector<uint8_t> &p)
{
  const size_t i = headerEnd(p); const size_t len = (static_cast<size_t>(p[i]) << 8) | p[i + 1];
  return std::vector<uint8_t>(p.begin() + static_cast<long>(i + 2 + len), p.end());
}
static std::vector<std::string> subscribeTopics(const std::vector<uint8_t> &p)
{
  std::vector<std::string> out; size_t i = headerEnd(p) + 2;
  while (i + 2 < p.size()) { const size_t len = (static_cast<size_t>(p[i]) << 8) | p[i + 1]; out.emplace_back(reinterpret_cast<const char *>(&p[i + 2]), len); i += 2 + len + 1; }
  return out;
}
static std::string connectClientId(const std::vector<uint8_t> &p)
{
  const size_t i = headerEnd(p) + 10; const size_t len = (static_cast<size_t>(p[i]) << 8) | p[i + 1];
  return std::string(reinterpret_cast<const char *>(&p[i + 2]), len);
}
static std::vector<uint8_t> encryptedCmd(uint32_t node, uint32_t cmdId, uint64_t data, uint32_t request)
{
  CMD_Message m = CMD_Message_init_zero;
  m.node_id = node; m.cmd_id = cmdId; m.cmd_data = data; m.request_id = request;
  uint8_t out[256]; size_t n = 0;
  encodeEncryptedMessage(CMD_Message_fields, &m, out, sizeof(out), n);
  return std::vector<uint8_t>(out, out + n);
}
static int g_pass = 0, g_fail = 0;
static void check(const std::string &n, bool ok, const std::string &d = "")
{
  std::printf("%s %s%s\n", ok ? "PASS" : "FAIL", n.c_str(), d.empty() ? "" : ("  [" + d + "]").c_str());
  (ok ? g_pass : g_fail)++;
}
static void printFrame(const std::vector<uint8_t> &packet)
{
  std::printf("FRAME %s ", publishTopic(packet).c_str());
  for (uint8_t b : publishPayload(packet)) std::printf("%02x", b);
  std::printf("\n");
}
static std::vector<std::vector<uint8_t>> publishesSince(size_t from)
{
  std::vector<std::vector<uint8_t>> out;
  for (size_t i = from; i < modem.mqttPackets.size(); ++i) if ((modem.mqttPackets[i][0] >> 4) == 3) out.push_back(modem.mqttPackets[i]);
  return out;
}
static bool monitorSaid(const char *text)
{
  return std::string(SerialMon.tx.begin(), SerialMon.tx.end()).find(text) != std::string::npos;
}
/* IWDG windows in simulated time (fakes/fake_platform.cpp, fakes/fake_watchdog.cpp). */
extern uint32_t g_watchdogLastRefreshMs;
extern uint32_t g_watchdogMaxGapMs;
extern void (*g_watchdogGapObserver)(uint32_t gapMs);
extern WatchdogStage g_fakeWatchdogStage;
static void startWatchdogWindow() { g_watchdogLastRefreshMs = FakeClock::nowMs; g_watchdogMaxGapMs = 0U; }
static uint32_t longestWatchdogWindow()
{
  return std::max<uint32_t>(g_watchdogMaxGapMs, FakeClock::nowMs - g_watchdogLastRefreshMs);
}
static const uint32_t kIwdgMs = AppConfig::kWatchdogTimeoutUs / 1000UL;

static void reconnectLoop(int passes)
{
  for (int i = 0; i < passes && !MqttClient.connected(); ++i)
  {
    FakeClock::nowMs += AppConfig::kMqttReconnectIntervalMs + 1U;
    (void)ensureMqttConnection();
  }
}

int main()
{
  SerialAt.onWrite = [](const uint8_t *d, size_t n) { modem.onBytes(d, n); };
  const std::string node = std::to_string(AppConfig::kNodeId);
  const std::string prefix = "wiot/Company_1/Region_1/";
  TelemetryArchive::begin();

  /* 1. Bring-up, identity and subscriptions */
  startWatchdogWindow();
  initializeMqttTransport();
  const bool up = ensureMqttConnection();
  const uint32_t bringUpWindow = longestWatchdogWindow();
  check("bring-up services the IWDG at the Arduino checkpoints (longest window below the timeout)",
        up && bringUpWindow < kIwdgMs, std::to_string(bringUpWindow) + " ms");
#if defined(USE_SIM800)
  const char *const bring[] = {"AT", "ATE0", "AT+CREG?", "AT+CIPSHUT", "AT+CGATT=1", "AT+CIPMUX=0", "AT+CIPHEAD=1",
                               "AT+CIPQSEND=0", "AT+CSTT=", "AT+CIICR", "AT+CIFSR", "AT+CIPSTART=\"TCP\""};
  check("SIM800 reset pulse on PB0 (open drain) before the UART is used", FakeGpio::simResetPulses == 1U && FakeGpio::simRst == 1,
        std::to_string(FakeGpio::simResetPulses) + " pulse(s)");
  check("modem UART at 9600 baud (Arduino MODEM_BAUD for SIM800)", SerialAt.baud == 9600U, std::to_string(SerialAt.baud));
#else
  const char *const bring[] = {"AT", "ATE0", "AT+CWMODE=1", "AT+CWJAP=", "AT+CIPCLOSE", "AT+CIPMUX=0", "AT+CIPSTART=\"TCP\""};
  check("ESP8266 enabled (PB7) and released from reset (PB8)", FakeGpio::espEn == 1 && FakeGpio::espRst == 1);
  check("modem UART at 115200 baud (Arduino MODEM_BAUD for ESP8266)", SerialAt.baud == 115200U, std::to_string(SerialAt.baud));
#endif
  bool sequence = true; std::string seq;
  size_t pos = 0;
  for (const char *expected : bring)
  {
    while (pos < modem.commands.size() && modem.commands[pos].rfind(expected, 0) != 0) ++pos;
    if (pos == modem.commands.size()) { sequence = false; seq += std::string(" missing:") + expected; break; }
  }
  for (auto &c : modem.commands) if (c.rfind("AT+CWJAP", 0) != 0 && c.rfind("AT+CSTT", 0) != 0) seq += " " + c;
  check("network bring-up AT sequence in order", up && sequence, seq);
  std::string clientId; std::vector<std::string> subs;
  for (auto &p : modem.mqttPackets) { if ((p[0] >> 4) == 1) clientId = connectClientId(p); if ((p[0] >> 4) == 8) subs = subscribeTopics(p); }
  check("MQTT CONNECT uses the Arduino node client ID wiot-<company>-<region>-<node>", clientId == "wiot-Company_1-Region_1-" + node, clientId);
  check("node subscribes to its own command topic and the broadcast topic",
        subs.size() == 2 && subs[0] == prefix + node + "/cmd" && subs[1] == prefix + "broadcast",
        subs.size() == 2 ? subs[0] + " " + subs[1] : "subscriptions: " + std::to_string(subs.size()));

  /* 2. Routine Status to /status */
  size_t mark = modem.mqttPackets.size();
  beginMqttCommandPriorityPass();
  const bool queued = triggerAsyncPublish();
  asyncPublishStep();
  auto pubs = publishesSince(mark);
  check("Status published to wiot/<company>/<region>/<node>/status",
        queued && pubs.size() == 1 && publishTopic(pubs[0]) == prefix + node + "/status" && takeAsyncPublishResult() == AsyncPublishResult::Success,
        pubs.empty() ? "nothing published" : publishTopic(pubs[0]));
  for (auto &p : pubs) printFrame(p);

  /* 3. Direct command -> ACK reply to /data */
  mark = modem.mqttPackets.size();
  modem.ipd(mqttPublish(prefix + node + "/cmd", encryptedCmd(AppConfig::kNodeId, CMD_SET_SAMPLING_PERIOD, 60U, 3001U)));
  beginMqttCommandPriorityPass();
  const bool pending = mqttCommandWorkPending();
  asyncPublishStep();
  pubs = publishesSince(mark);
  check("SRATE command on the node topic applied and its ACK published to /data ahead of Status",
        pending && pubs.size() == 1 && publishTopic(pubs[0]) == prefix + node + "/data",
        pubs.empty() ? "no reply" : publishTopic(pubs[0]));
  for (auto &p : pubs) printFrame(p);

  /* 4. A command drops a queued Status (Arduino: stale control-state snapshot) */
  beginMqttCommandPriorityPass();
  (void)triggerAsyncPublish();
  mark = modem.mqttPackets.size();
  modem.ipd(mqttPublish(prefix + node + "/cmd", encryptedCmd(AppConfig::kNodeId, CMD_GET_TELEMETRY, 0U, 3002U)));
  serviceMqttPriorityCommands();
  asyncPublishStep();
  pubs = publishesSince(mark);
  check("queued Status dropped when a command arrives; only the GOSTM reply is sent",
        takeAsyncPublishResult() == AsyncPublishResult::Failure && pubs.size() == 1 && publishTopic(pubs[0]) == prefix + node + "/data",
        std::to_string(pubs.size()) + " publish(es)");
  for (auto &p : pubs) printFrame(p);

  /* 5. Broadcast and wrong-node commands */
  beginMqttCommandPriorityPass();
  mark = modem.mqttPackets.size();
  modem.ipd(mqttPublish(prefix + "broadcast", encryptedCmd(0U, CMD_SET_TRANSMISSION_PERIOD, 120U, 3003U)));
  beginMqttCommandPriorityPass();
  asyncPublishStep();
  pubs = publishesSince(mark);
  check("broadcast STRAN applied with an ACK", pubs.size() == 1 && appState().transmissionPeriodMs == 120000U, std::to_string(pubs.size()) + " publish(es)");
  for (auto &p : pubs) printFrame(p);
  mark = modem.mqttPackets.size();
  modem.ipd(mqttPublish(prefix + node + "/cmd", encryptedCmd(AppConfig::kNodeId + 1U, CMD_SET_SAMPLING_PERIOD, 90U, 3004U)));
  beginMqttCommandPriorityPass();
  asyncPublishStep();
  check("payload node different from the topic node is rejected without a reply", publishesSince(mark).empty());

  /* 6. Link loss and reconnect */
#if defined(USE_SIM800)
  modem.respond("\r\n+PDP: DEACT\r\n");
#else
  modem.respond("\r\nCLOSED\r\n");
#endif
  beginMqttCommandPriorityPass();
  MqttClient.service();
  const bool dropped = !MqttClient.connected();
  const size_t commandsBefore = modem.commands.size();
  reconnectLoop(3);
#if defined(USE_SIM800)
  bool rejoined = false; for (size_t i = commandsBefore; i < modem.commands.size(); ++i) rejoined |= modem.commands[i] == "AT+CIICR";
  check("+PDP: DEACT detected; GPRS re-attached and MQTT session reopened", dropped && rejoined && MqttClient.connected());

  /* 6b. A silent modem is not hidden from the IWDG (Arduino TinyGSM behaviour) */
  modem.respond("\r\n+PDP: DEACT\r\n");
  MqttClient.service();
  modem.ignore = "AT+CIICR";
  static uint32_t stuckGap = 0U;
  static WatchdogStage stuckStage = WatchdogStage::Unknown;
  g_watchdogGapObserver = [](uint32_t gap) { if (gap > stuckGap) { stuckGap = gap; stuckStage = g_fakeWatchdogStage; } };
  const size_t stuckMark = modem.commands.size();
  FakeClock::nowMs += AppConfig::kMqttReconnectIntervalMs + 1U;
  startWatchdogWindow();
  const bool stuckJoin = ensureMqttConnection();
  g_watchdogGapObserver = nullptr;
  size_t attaches = 0U;
  for (size_t i = stuckMark; i < modem.commands.size(); ++i) attaches += modem.commands[i] == "AT+CIICR";
  check("silent AT+CIICR: no IWDG refresh for longer than the timeout, stage SIM800 GPRS attach (the board resets there)",
        !stuckJoin && stuckGap > kIwdgMs && stuckStage == WatchdogStage::GprsAttach,
        std::to_string(stuckGap) + " ms without a refresh");
  check("SIM800 makes 5 registration/GPRS attempts in one call, then reports it (Arduino connectNetwork())",
        attaches == 5U && monitorSaid("GPRS connection failed after retries!"), std::to_string(attaches) + " attach attempts");
  modem.ignore.clear();
  reconnectLoop(3);
  check("the modem answers again: GPRS re-attached and MQTT reopened", MqttClient.connected());
#else
  check("CLOSED detected and a new TCP+MQTT session opened", dropped && MqttClient.connected() && modem.commands.size() > commandsBefore);
#endif

#if !defined(USE_SIM800)
  /* 7. Wi-Fi fallback stored in the EEPROM image (Arduino record at address 0) */
  check("fallback Wi-Fi saved and verified in the EEPROM image", WifiCredentialStore::save("FallbackNet", "fallback-pass"));
  WifiCredentialStore::Credentials stored{};
  check("stored record decodes (magic WIFI, version 1, checksum)", WifiCredentialStore::load(stored) && std::string(stored.ssid) == "FallbackNet");
  modem.acceptSsid = "FallbackNet";
  modem.failCipstart = 3; // three broker failures refresh the Wi-Fi link (Arduino)
  MqttClient.disconnect();
  reconnectLoop(8);
  bool usedFallback = false; for (auto &c : modem.commands) usedFallback |= c.rfind("AT+CWJAP=\"FallbackNet\"", 0) == 0;
  check("configured Wi-Fi fails -> saved flash fallback joins -> MQTT reconnects", usedFallback && MqttClient.connected());

  /* 8. Network retry policy: stage-1 budget resets the ESP8266 */
  modem.acceptSsid = "nobody";
  modem.failCipstart = 3;
  const unsigned resetsBefore = FakeGpio::espResetPulses;
  MqttClient.disconnect();
  SerialMon.rx.clear();
  for (int i = 0; i < 40 && FakeGpio::espResetPulses == resetsBefore; ++i) { FakeClock::nowMs += 5000U; (void)ensureMqttConnection(); }
  check("after APP_NETWORK_RETRIES_PER_STAGE failed joins the ESP8266 is hardware-reset (stage 1)",
        FakeGpio::espResetPulses == resetsBefore + 1U && monitorSaid("First retry budget exhausted"));
  check("the operator Wi-Fi prompt was offered once and timed out without blocking forever", monitorSaid("Enter new fallback WiFi credentials"));
  modem.acceptSsid = "";
  reconnectLoop(10);

  /* 9. ESP8266 deep sleep for Standby profiles */
  mark = modem.mqttPackets.size();
  const bool slept = prepareMqttTransportForPowerDown(1000U);
  bool disconnectSent = false; for (size_t i = mark; i < modem.mqttPackets.size(); ++i) disconnectSent |= modem.mqttPackets[i][0] == 0xE0;
  check("power-down: MQTT DISCONNECT, then AT+GSLP=0", slept && disconnectSent && modem.sent("AT+GSLP=0"));
#else
  check("SIM800 power-down refused (PWRKEY not routed), as the Arduino", !prepareMqttTransportForPowerDown(1000U));
#endif

  std::printf("MQTT NODE SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
