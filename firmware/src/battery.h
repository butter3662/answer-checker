// 배터리 잔량 (%) — 1100mAh 리튬폴리머, 전압으로 추정
// - 쉬고 있을 때의 전압(OCV)과 잔량의 관계표를 직선으로 이어서 잔량을 구한다.
// - 사용 중에는 전류 때문에 전압이 조금 낮게 읽혀서 LOAD_COMP만큼 더해 준다.
// - 100mAh(약 9%)를 남겨 둔 시점을 0%로 보여 준다 (완전 방전을 막기 위한 여유분).
// - 충전 중에는 전압이 실제보다 높게 읽혀서 %를 믿기 어렵다 → "충전 중"으로 표시.
// CHG_DET(EXIO7): 0 = 충전 중, 1 = 충전 안 함(완충 또는 USB 없음) — 실측으로 확인
#pragma once
#include <Arduino.h>

#if defined(BOARD_WAVESHARE_S3CAM)
namespace batt {

static const float CAPACITY_MAH = 1100.0f;
static const float RESERVE_MAH = 100.0f;
static const float LOAD_COMP = 0.03f;   // V — 사용 중 전압 강하 보정
// 충전 중에는 충전기가 전류를 밀어 넣어서 단자 전압이 실제(휴지) 전압보다 높게 읽힘.
// 실측: USB를 꽂자 3.79V → 4.09V (약 +0.3V). 그만큼 빼서 실제 잔량을 추정한다.
static const float CHARGE_RISE = 0.28f; // V

// 리튬폴리머 단셀 휴지 전압 → 잔량(%) 대략값
static const float OCV_V[] = {3.30f, 3.45f, 3.68f, 3.74f, 3.77f, 3.79f, 3.82f, 3.87f, 3.92f, 4.00f, 4.10f, 4.20f};
static const float OCV_P[] = {0, 5, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};

inline float volts = -1;  // 평균 낸 전압
inline unsigned long lastAt = 0;

inline float rawSoc(float v) {
  const int n = sizeof(OCV_V) / sizeof(OCV_V[0]);
  if (v <= OCV_V[0]) return 0;
  if (v >= OCV_V[n - 1]) return 100;
  for (int i = 1; i < n; i++)
    if (v < OCV_V[i]) return OCV_P[i - 1] + (OCV_P[i] - OCV_P[i - 1]) * (v - OCV_V[i - 1]) / (OCV_V[i] - OCV_V[i - 1]);
  return 100;
}

inline bool charging() { return chargingState() == 0; }

// ADC를 8번 읽어 평균 → 이전 값과 섞어서(지수 평균) 흔들림을 줄임
inline void update(bool force = false) {
  if (!force && lastAt && millis() - lastAt < 2000) return;
  lastAt = millis();
  long sum = 0;
  int n = 0;
  for (int i = 0; i < 8; i++) {
    int r = exio::adcRaw();
    if (r >= 0) { sum += r; n++; }
    delay(2);
  }
  if (!n) return;
  float v = batteryVolts((int)(sum / n));
  volts = (volts < 0 || force) ? v : volts * 0.7f + v * 0.3f;
}

// 보여 줄 잔량(%): 0~100, 알 수 없으면 -1
inline int percent() {
  update();
  if (volts < 0) return -1;
  float soc = charging() ? rawSoc(volts - CHARGE_RISE) : rawSoc(volts + LOAD_COMP);
  float reserve = RESERVE_MAH / CAPACITY_MAH * 100.0f;
  float p = (soc - reserve) / (100.0f - reserve) * 100.0f;
  if (p < 0) p = 0;
  if (p > 100) p = 100;
  return (int)(p + 0.5f);
}

// 짧은 표시용 글자 (OLED 오른쪽 위 등)
inline String shortText() {
  int p = percent();
  if (p < 0) return "";
  if (charging()) return "충전" + String(p) + "%";
  return String(p) + "%";
}

}  // namespace batt
#else
namespace batt {
inline float volts = -1;
inline bool charging() { return false; }
inline void update(bool = false) {}
inline int percent() { return -1; }
inline String shortText() { return ""; }
}  // namespace batt
#endif
