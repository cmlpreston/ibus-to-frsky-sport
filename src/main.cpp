#include <Arduino.h>
#include <driver/uart.h>

namespace {

// XIAO ESP32-C3 pin labels (GPIOs in parentheses).
constexpr int kIbusTx = D6;   // GPIO21
constexpr int kIbusRx = D7;   // GPIO20
constexpr int kSportTx = D3;  // GPIO5
constexpr int kSportRx = D2;  // GPIO4

constexpr uint32_t kIbusBaud = 115200;
constexpr uint32_t kSportBaud = 57600;
constexpr uint8_t kFirstIbusAddress = 1;
constexpr uint8_t kLastIbusAddress = 15;
constexpr uint8_t kIbusTypeRpm = 0x02;
constexpr uint8_t kSportRpmPhysicalId = 0xE4;
constexpr uint16_t kSportRpmAppId = 0x0500;
constexpr uint32_t kIbusReplyTimeoutUs = 5000;
constexpr uint32_t kIbusPollPeriodMs = 100;
constexpr uint32_t kStatusPeriodMs = 1000;
constexpr uint32_t kRpmStaleMs = 1000;

#ifndef ENABLE_SPORT_TX
#define ENABLE_SPORT_TX 0
#endif
constexpr bool kEnableSportTx = ENABLE_SPORT_TX != 0;

HardwareSerial ibus(1);
HardwareSerial sport(0);

enum class IbusState : uint8_t { ScanType, WaitType, PollValue, WaitValue };
IbusState ibusState = IbusState::ScanType;
uint8_t scanAddress = kFirstIbusAddress;
uint8_t rpmAddress = 0;
uint8_t rpmValueBytes = 2;
uint32_t transactionStartedUs = 0;
uint32_t nextIbusActionMs = 0;
uint32_t rpm = 0;
uint32_t lastRpmMs = 0;

uint8_t ibusFrame[32];
uint8_t ibusFrameLength = 0;
uint8_t ibusFramePosition = 0;

uint32_t ibusQueries = 0;
uint32_t ibusFrames = 0;
uint32_t ibusChecksumErrors = 0;
uint32_t sportPolls = 0;
uint32_t sportReplies = 0;
uint32_t lastStatusMs = 0;
bool sportSawDelimiter = false;

uint16_t ibusChecksum(const uint8_t *data, size_t lengthWithoutChecksum) {
  uint16_t checksum = 0xFFFF;
  for (size_t i = 0; i < lengthWithoutChecksum; ++i) checksum -= data[i];
  return checksum;
}

bool validIbusFrame(const uint8_t *frame, size_t length) {
  if (length < 4 || frame[0] != length) return false;
  const uint16_t expected = ibusChecksum(frame, length - 2);
  const uint16_t received = frame[length - 2] |
                            (static_cast<uint16_t>(frame[length - 1]) << 8);
  return expected == received;
}

void sendIbusQuery(uint8_t command, uint8_t address) {
  const uint8_t commandAddress = command | (address & 0x0F);
  uint8_t query[4] = {0x04, commandAddress, 0, 0};
  const uint16_t checksum = ibusChecksum(query, 2);
  query[2] = checksum & 0xFF;
  query[3] = checksum >> 8;

  // The external one-wire interface must release the bus when TX is idle.
  // Any local TX echo is harmless: requests are 4 bytes while the type and
  // RPM replies accepted below are 6+ bytes.
  ibus.write(query, sizeof(query));
  ibus.flush();
  ++ibusQueries;
  transactionStartedUs = micros();
}

void advanceScanAddress() {
  ++scanAddress;
  if (scanAddress > kLastIbusAddress) scanAddress = kFirstIbusAddress;
  ibusState = IbusState::ScanType;
  nextIbusActionMs = millis() + 25;
}

void handleIbusFrame(const uint8_t *frame, uint8_t length) {
  if (!validIbusFrame(frame, length)) {
    ++ibusChecksumErrors;
    return;
  }
  ++ibusFrames;
  const uint8_t command = frame[1] & 0xF0;
  const uint8_t address = frame[1] & 0x0F;

  if (command == 0x90 && length >= 6 && address == scanAddress) {
    const uint8_t sensorType = frame[2];
    const uint8_t valueBytes = frame[3];
    Serial.printf("IBUS type address=%u sensor=0x%02X bytes=%u%s\n", address,
                  sensorType, valueBytes,
                  sensorType == kIbusTypeRpm ? " CPD02/RPM" : "");
    if (sensorType == kIbusTypeRpm && (valueBytes == 2 || valueBytes == 4)) {
      rpmAddress = address;
      rpmValueBytes = valueBytes;
      ibusState = IbusState::PollValue;
      nextIbusActionMs = millis() + 10;
    } else {
      advanceScanAddress();
    }
    return;
  }

  if (command == 0xA0 && address == rpmAddress &&
      length >= static_cast<uint8_t>(4 + rpmValueBytes)) {
    uint32_t value = 0;
    for (uint8_t i = 0; i < rpmValueBytes; ++i) {
      value |= static_cast<uint32_t>(frame[2 + i]) << (8 * i);
    }
    rpm = value;
    lastRpmMs = millis();
    ibusState = IbusState::PollValue;
    nextIbusActionMs = millis() + kIbusPollPeriodMs;
    return;
  }
}

void receiveIbus() {
  while (ibus.available()) {
    const uint8_t byte = ibus.read();
    if (ibusFramePosition == 0) {
      if (byte < 4 || byte > sizeof(ibusFrame)) continue;
      ibusFrameLength = byte;
      ibusFrame[ibusFramePosition++] = byte;
      continue;
    }
    ibusFrame[ibusFramePosition++] = byte;
    if (ibusFramePosition == ibusFrameLength) {
      handleIbusFrame(ibusFrame, ibusFrameLength);
      ibusFramePosition = 0;
      ibusFrameLength = 0;
    }
  }
}

void serviceIbus() {
  receiveIbus();
  const uint32_t nowMs = millis();
  const uint32_t nowUs = micros();

  if ((ibusState == IbusState::WaitType || ibusState == IbusState::WaitValue) &&
      static_cast<uint32_t>(nowUs - transactionStartedUs) > kIbusReplyTimeoutUs) {
    if (ibusState == IbusState::WaitType) {
      advanceScanAddress();
    } else {
      ibusState = IbusState::PollValue;
      nextIbusActionMs = nowMs + kIbusPollPeriodMs;
      if (lastRpmMs != 0 && nowMs - lastRpmMs > 3000) {
        Serial.println("IBUS RPM sensor lost; rescanning");
        rpmAddress = 0;
        scanAddress = kFirstIbusAddress;
        ibusState = IbusState::ScanType;
      }
    }
  }

  if (static_cast<int32_t>(nowMs - nextIbusActionMs) < 0) return;
  if (ibusState == IbusState::ScanType) {
    sendIbusQuery(0x90, scanAddress);
    ibusState = IbusState::WaitType;
  } else if (ibusState == IbusState::PollValue) {
    sendIbusQuery(0xA0, rpmAddress);
    ibusState = IbusState::WaitValue;
  }
}

uint8_t sportChecksum(const uint8_t *data, size_t length) {
  uint16_t checksum = 0;
  for (size_t i = 0; i < length; ++i) {
    checksum += data[i];
    checksum += checksum >> 8;
    checksum &= 0xFF;
  }
  return 0xFF - checksum;
}

void sportWriteEscaped(uint8_t byte) {
  if (byte == 0x7D || byte == 0x7E) {
    sport.write(0x7D);
    sport.write(byte ^ 0x20);
  } else {
    sport.write(byte);
  }
}

void sendSportRpm() {
  const uint32_t now = millis();
  const uint32_t value = (lastRpmMs != 0 && now - lastRpmMs <= kRpmStaleMs)
                             ? rpm
                             : 0;
  uint8_t frame[8] = {
      0x10,
      static_cast<uint8_t>(kSportRpmAppId & 0xFF),
      static_cast<uint8_t>(kSportRpmAppId >> 8),
      static_cast<uint8_t>(value & 0xFF),
      static_cast<uint8_t>((value >> 8) & 0xFF),
      static_cast<uint8_t>((value >> 16) & 0xFF),
      static_cast<uint8_t>((value >> 24) & 0xFF),
      0,
  };
  frame[7] = sportChecksum(frame, 7);

  delayMicroseconds(400);
  pinMode(kSportTx, OUTPUT);
  for (uint8_t byte : frame) sportWriteEscaped(byte);
  sport.flush();
  pinMode(kSportTx, INPUT);  // Release the shared S.Port line immediately.
  ++sportReplies;
}

void serviceSport() {
  while (sport.available()) {
    const uint8_t byte = sport.read();
    if (sportSawDelimiter) {
      sportSawDelimiter = false;
      if (byte == kSportRpmPhysicalId) {
        ++sportPolls;
        if (kEnableSportTx) sendSportRpm();
      }
    }
    if (byte == 0x7E) sportSawDelimiter = true;
  }
}

void printStatus() {
  const uint32_t now = millis();
  if (now - lastStatusMs < kStatusPeriodMs) return;
  lastStatusMs = now;
  const bool live = lastRpmMs != 0 && now - lastRpmMs <= kRpmStaleMs;
  Serial.printf(
      "STATUS ibus=%s addr=%u rpm=%s%lu queries=%lu frames=%lu crc=%lu "
      "sport_polls=%lu sport_replies=%lu sport_tx=%s\n",
      rpmAddress ? "found" : "scanning", rpmAddress, live ? "" : "stale/",
      static_cast<unsigned long>(rpm), static_cast<unsigned long>(ibusQueries),
      static_cast<unsigned long>(ibusFrames),
      static_cast<unsigned long>(ibusChecksumErrors),
      static_cast<unsigned long>(sportPolls),
      static_cast<unsigned long>(sportReplies), kEnableSportTx ? "ON" : "OFF");
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(800);

  ibus.begin(kIbusBaud, SERIAL_8N1, kIbusRx, kIbusTx, false);
  // The recommended two-NPN interface inverts both paths. Inverting UART1's
  // RX and TX internally restores ordinary, non-inverted i-BUS bytes while
  // keeping every ESP32-C3 pin safely on the 3.3 V side of the interface.
  ESP_ERROR_CHECK(uart_set_line_inverse(
      UART_NUM_1, UART_SIGNAL_RXD_INV | UART_SIGNAL_TXD_INV));
  sport.begin(kSportBaud, SERIAL_8N1, kSportRx, kSportTx, true);
  pinMode(kSportTx, INPUT);

  Serial.println();
  Serial.println("CPD02 i-BUS -> FrSky S.Port RPM bridge");
  Serial.printf("C3 pins: iBUS TX=D6/GPIO%d RX=D7/GPIO%d; S.Port TX=D3/GPIO%d "
                "RX=D2/GPIO%d\n",
                kIbusTx, kIbusRx, kSportTx, kSportRx);
  Serial.printf("S.Port output is %s (build flag ENABLE_SPORT_TX=%d)\n",
                kEnableSportTx ? "ENABLED" : "DISABLED", ENABLE_SPORT_TX);
}

void loop() {
  serviceIbus();
  serviceSport();
  printStatus();
  delay(1);
}
