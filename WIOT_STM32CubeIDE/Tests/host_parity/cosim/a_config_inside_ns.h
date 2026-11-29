/* Included INSIDE namespace A_side. Supplies the Arduino surface and the
 * production LoRa constants copied from Node/IoT_Node_Encrypted/src/config/AppConfig.h
 * (lines 891 and 1008-1050), so the real src/radio/LoraLink.cpp compiles unchanged. */
struct HardwareSerial {
  bool isLora = false;
  template<class T> void print(const T&) {} template<class T> void print(const T&, int) {}
  template<class T> void println(const T&) {} void println() {}
  void begin(unsigned, int) {} void end() {}
  int available();
  int read();
  int availableForWrite() { return 512; }
  size_t write(uint8_t value);
  void flush() {}
};
constexpr int HIGH = 1, LOW = 0, OUTPUT = 1, HEX = 16, INPUT = 0;
uint32_t millis();
uint32_t micros();
void digitalWrite(uint32_t, int);
void pinMode(uint32_t, int);
int digitalRead(uint32_t);
void delay(unsigned);
void delayMicroseconds(unsigned);
void yield();
enum class WatchdogStage { LoraTransmit, LoraAckWait, MainLoop };
void serviceHardwareWatchdog();
void serviceHardwareWatchdog(WatchdogStage);
namespace AppConfig {
constexpr size_t kCodecBufferSize = 640;          /* AppConfig.h:757 */
constexpr size_t kLoraSingleUplinkMaxWireBytes = 240U; /* :1023 */
constexpr size_t kLoraMaxWireFrameBytes = 48U;    /* :1024 */
constexpr size_t kLoraReassemblyContextCount = 8U, kLoraPendingFrameCount = 4U; /* :892-893 */
constexpr uint16_t kNodeId = COSIM_A_NODE_ID, kGatewayNodeId = 0, kLoraNetworkId = 0x4547;
constexpr uint32_t kLoraRxPin = 12, kLoraTxPin = 11, kLoraAuxPin = 13, kLoraMd0Pin = 1, kLoraMd1Pin = 2;
constexpr bool kEnableLoraErrorHexLogs = false, kEnableLoraFrameHexLogs = false;
constexpr bool kLoraModuleSupportsRssi = false, kEnableAs32RssiDiagnostics = false;
constexpr uint32_t kLoraDiagnosticsPeriodMs = 5000UL;
constexpr uint32_t kLoraAuxBusyDetectTimeoutMs = 200UL, kLoraInterPacketGuardMs = 500UL, kLoraFinalPacketGuardMs = 200UL;
constexpr uint32_t kLoraFragmentAckTimeoutMs = 12000UL, kLoraCoordinatedAckTimeoutMs = 2500UL; /* :1034-1037 */
constexpr uint8_t kLoraFragmentMaxAttempts = 3U;
constexpr uint32_t kLoraFragmentRetryBackoffMs = 250UL, kLoraPostAckGuardMs = 500UL;
constexpr uint32_t kLoraRxAssemblyTimeoutMs = 4000UL, kLoraTransactionPriorityMs = 15000UL, kLoraFragmentAssemblyTimeoutMs = 60000UL;
constexpr uint32_t kLoraUartWriteTimeoutMs = 3000UL, kLoraTxCompleteTimeoutMs = 10000UL;
}
namespace AS32Config {
constexpr unsigned kUartBaudRate = 9600; constexpr int kSerialMode = 0;
struct RssiReadings { bool dataValid = false, environmentValid = false; int16_t dataDbm = 0, environmentDbm = 0; uint8_t dataRaw = 0, environmentRaw = 0; };
inline bool queryRssi(HardwareSerial&, uint32_t, RssiReadings&) { return false; }
inline bool waitForAuxHigh(uint32_t, uint32_t, void (*)(uint32_t) = nullptr) { return true; }
inline void printConfigSummary(HardwareSerial&) {}
inline void applyConfigurationIfEnabled(HardwareSerial&, HardwareSerial&, uint32_t, uint32_t, uint32_t) {}
}
