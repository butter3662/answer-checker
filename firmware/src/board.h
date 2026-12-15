// 보드별 핀·전원 처리
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include "esp_camera.h"

static const int PIN_BOOT = 0;  // BOOT 버튼 (누르면 LOW) — 두 보드 공통

#if defined(BOARD_WAVESHARE_S3CAM)
// ===================== Waveshare ESP32-S3-CAM-OVxxxx =====================
// 핀 출처: Waveshare 공식 회로도(ESP32-S3-CAM-XXXX-schematic.pdf)와 공식 예제 02_CameraWebServer
#define BOARD_NAME "Waveshare ESP32-S3-CAM"
#define CAM_PIN_XCLK  38
#define CAM_PIN_D7    21
#define CAM_PIN_D6    39
#define CAM_PIN_D5    40
#define CAM_PIN_D4    42
#define CAM_PIN_D3    46
#define CAM_PIN_D2    48
#define CAM_PIN_D1    47
#define CAM_PIN_D0    45
#define CAM_PIN_VSYNC 17
#define CAM_PIN_HREF  18
#define CAM_PIN_PCLK  41
static const int PIN_I2C_SDA = 8;   // 카메라 SCCB·IO 확장칩·오디오 코덱이 함께 쓰는 I2C
static const int PIN_I2C_SCL = 7;
static const int PIN_PWR_KEY = 15;  // 측면 PWR 버튼

// IO 확장칩(CH32V003, I2C 주소 0x24)
//  EXIO3=CAM_PWDN(입력으로 두면 카메라 켜짐), EXIO4=스피커 앰프, EXIO5=BAT_EN(배터리 전원 유지),
//  EXIO6=PWR_LED, EXIO7=CHG_DET(입력), ADC=배터리 전압(분압)
namespace exio {
static const uint8_t ADDR = 0x24;
static const uint8_t REG_MODE = 0x02, REG_OUT = 0x03, REG_IN = 0x04, REG_ADC = 0x06;
static const uint8_t BIT_BAT_EN = 5, BIT_LED = 6, BIT_CHG = 7;
static uint8_t outVal = 0;
static bool ok = false;
// LED 깜빡임 작업과 메인 작업이 동시에 확장칩을 건드리므로 잠금
inline SemaphoreHandle_t lockH() {
  static SemaphoreHandle_t m = xSemaphoreCreateRecursiveMutex();
  return m;
}
struct Guard {
  Guard() { xSemaphoreTakeRecursive(lockH(), portMAX_DELAY); }
  ~Guard() { xSemaphoreGiveRecursive(lockH()); }
};

inline bool write(uint8_t reg, uint8_t v) {
  Guard g;
  Wire.beginTransmission(ADDR);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission(true) == 0;
}
inline bool read(uint8_t reg, uint8_t *buf, uint8_t n) {
  Guard g;
  Wire.beginTransmission(ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(ADDR, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}
inline void setBit(uint8_t bit, bool on) {
  Guard g;
  if (on) outVal |= (1 << bit); else outVal &= ~(1 << bit);
  write(REG_OUT, outVal);
}
// 공식 BSP와 같은 설정: 0,1,2,4,5,6 출력 / 3,7 입력, 0,1,2,5,6 HIGH (앰프 4는 끔)
inline void begin() {
  ok = write(REG_MODE, 0x77);
  outVal = 0x67;
  ok = ok && write(REG_OUT, outVal);
}
inline int adcRaw() {
  uint8_t b[2];
  if (!read(REG_ADC, b, 2)) return -1;
  return (b[1] << 8) | b[0];
}
inline int inputs() {
  uint8_t b;
  if (!read(REG_IN, &b, 1)) return -1;
  return b;
}
}  // namespace exio

inline void boardEarlyInit() {
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, 100000);
  exio::begin();  // BAT_EN을 바로 켜서, 배터리로 켰을 때 PWR 버튼에서 손을 떼도 꺼지지 않게 함
  pinMode(PIN_PWR_KEY, INPUT);
}
inline void boardCameraBus(camera_config_t &c) {
  // 카메라도 같은 I2C 버스를 씀 → 이미 열린 Wire(포트 0)를 공유
  c.pin_sccb_sda = -1;
  c.pin_sccb_scl = -1;
  c.sccb_i2c_port = 0;
  c.pin_pwdn = -1;
  c.pin_reset = -1;
}
inline void ledSet(bool on) { exio::setBit(exio::BIT_LED, on); }
inline bool hasBattery() { return true; }
// 배터리 전압 추정: 회로도상 200k/100k 분압(1/3), 확장칩 ADC를 10비트·3.3V 기준으로 가정 → 실측으로 보정 필요
inline float batteryVolts(int raw) { return raw < 0 ? -1 : raw * 3.3f / 1023.0f * 3.0f; }
// CHG_DET(EXIO7)을 20번 읽어 1이 나온 횟수 (진단용, 읽기 실패 시 -1)
inline int chgOnes() {
  int ones = 0;
  for (int i = 0; i < 20; i++) {
    int v = exio::inputs();
    if (v < 0) return -1;
    ones += (v >> exio::BIT_CHG) & 1;
    delay(5);
  }
  return ones;
}
// 0 = 충전 중, 1 = 아님, -1 = 읽기 실패
// 충전 칩의 충전 표시 핀은 USB가 없으면 떠 있어서(어디에도 안 이어짐) 0/1이 제멋대로 나올 수 있음 →
// 20번 모두 0일 때만 충전 중으로 봄
inline int chargingState() {
  int ones = chgOnes();
  if (ones < 0) return -1;
  return ones == 0 ? 0 : 1;
}
inline int pwrKeyLevel() { return digitalRead(PIN_PWR_KEY); }
inline void boardPowerOff() { exio::setBit(exio::BIT_BAT_EN, false); }
// 카메라 하드웨어 리셋: PWDN(EXIO3)을 잠깐 출력으로 바꿔 HIGH→LOW로 흔든 뒤 원래대로(입력) 돌려놓음.
// 소프트웨어 재초기화로 안 풀리는 "보라색·프레임 없음" 먹통을, USB를 뽑았다 꽂는 것처럼 풀기 위함.
// 극성이 반대여도 HIGH·LOW 구간을 모두 거치므로 한 번은 꺼졌다 켜짐.
inline void boardCameraReset() {
  exio::Guard g;
  exio::write(exio::REG_MODE, 0x7F);
  exio::setBit(3, true);  delay(300);
  exio::setBit(3, false); delay(300);
  exio::write(exio::REG_MODE, 0x77);
  delay(200);
}  // USB 연결 중이면 꺼지지 않음

#elif defined(BOARD_XIAO_S3SENSE)
// ===================== Seeed XIAO ESP32S3 Sense =====================
#define BOARD_NAME "XIAO ESP32S3 Sense"
#define CAM_PIN_XCLK  10
#define CAM_PIN_SIOD  40
#define CAM_PIN_SIOC  39
#define CAM_PIN_D7    48
#define CAM_PIN_D6    11
#define CAM_PIN_D5    12
#define CAM_PIN_D4    14
#define CAM_PIN_D3    16
#define CAM_PIN_D2    18
#define CAM_PIN_D1    17
#define CAM_PIN_D0    15
#define CAM_PIN_VSYNC 38
#define CAM_PIN_HREF  47
#define CAM_PIN_PCLK  13
static const int PIN_LED = 21;  // LOW = 켜짐
inline void boardCameraReset() {}
inline void boardEarlyInit() { pinMode(PIN_LED, OUTPUT); digitalWrite(PIN_LED, HIGH); }
inline void boardCameraBus(camera_config_t &c) {
  c.pin_sccb_sda = CAM_PIN_SIOD;
  c.pin_sccb_scl = CAM_PIN_SIOC;
  c.pin_pwdn = -1;
  c.pin_reset = -1;
}
inline void ledSet(bool on) { digitalWrite(PIN_LED, on ? LOW : HIGH); }
inline bool hasBattery() { return false; }
inline int  adcRawDummy() { return -1; }
namespace exio { inline int adcRaw() { return -1; } }
inline float batteryVolts(int) { return -1; }
inline int chargingState() { return -1; }
inline int chgOnes() { return -1; }
inline int pwrKeyLevel() { return -1; }
inline void boardPowerOff() {}
#else
#error "보드를 정해 주세요 (BOARD_WAVESHARE_S3CAM 또는 BOARD_XIAO_S3SENSE)"
#endif
