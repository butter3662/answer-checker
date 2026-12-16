// 배터리 잔량 (%) — 1100mAh 리튬폴리머, 전압으로 추정
// - 쉬고 있을 때의 전압(OCV)과 잔량의 관계표를 직선으로 이어서 잔량을 구한다.
// - 사용 중에는 전류 때문에 전압이 조금 낮게 읽혀서 LOAD_COMP만큼 더해 준다.
// - 100mAh(약 9%)를 남겨 둔 시점을 0%로 보여 준다 (완전 방전을 막기 위한 여유분).
// - 충전 중에는 전압이 실제보다 높게 읽혀서 %를 믿기 어렵다 → "충전 중"으로 표시.
// CHG_DET(EXIO7): 0 = 충전 중, 1 = 충전 안 함(완충 또는 USB 없음) — 실측으로 확인
#pragma once
#include <Arduino.h>

#if defined(BOARD_WAVESHARE_S3CAM)
#include <Preferences.h>
#include <WiFi.h>
namespace batt {

static const float CAPACITY_MAH = 1100.0f;
static const float RESERVE_MAH = 100.0f;
// 사용 중 전압 강하 보정: 실측(배터리 기록)으로 켤 때(Wi-Fi 켜기 전) 3.90V → 1분 뒤 3.78V,
// 즉 Wi-Fi가 켜져 있으면 약 0.11V 낮게 읽힘. Wi-Fi가 꺼져 있을 땐 작게 둠
inline float loadComp() { return WiFi.status() == WL_CONNECTED ? 0.11f : 0.03f; }
#define LOAD_COMP (loadComp())
static const float JUMP_V = 0.12f;      // 이만큼 몇 초 만에 뛰면 충전기 꽂음/뺌으로 봄

// 리튬폴리머 단셀 휴지 전압 → 잔량(%) 대략값
static const float OCV_V[] = {3.30f, 3.45f, 3.68f, 3.74f, 3.77f, 3.79f, 3.82f, 3.87f, 3.92f, 4.00f, 4.10f, 4.20f};
static const float OCV_P[] = {0, 5, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100};

inline float volts = -1;   // 흔들림을 줄인 전압 (지수 평균)
inline float rawV = -1;    // 이번에 읽은 전압 (8번 평균)
inline unsigned long lastAt = 0;

// 충전 보정값: 충전 중엔 충전기가 전류를 밀어 넣어 전압이 실제(휴지)보다 높게 읽힘.
// 충전기를 꽂거나 뺄 때 전압이 뛰는 크기를 그때마다 재서 이 값으로 씀 (처음 기본값은 실측 0.28V)
inline float rise = 0.28f;
inline bool usbIn = false;     // 충전기 연결 여부 (전압이 뛰는 것으로 판단)
inline float shownMax = -1;    // 충전 중 표시 %가 내려가지 않게
inline String event = "";      // 기록용: 방금 일어난 일 (battlog가 가져감)
// 충전 중 잔량은 전압 대신 '꽂을 때 잔량 + 충전 전류 × 시간'으로 셈 (충전 중 전압은 실제와 차이가 커서)
// 충전 전류(기기 소비를 뺀 순수 충전량)는 뺄 때마다 실제 잔량과 비교해 스스로 맞춤
inline float chgMa = 300.0f;          // 순 충전 전류 (mA), NVS에 저장
inline float socIn = -1;              // 꽂을 때 잔량(원래 %, 0~100)
inline unsigned long inAt = 0;        // 꽂은 때
inline unsigned long outAt = 0;       // 뺀 때 (잠시 뒤 안정된 전압으로 충전 전류를 맞춤)
inline float learnSocIn = -1, learnHours = 0;

struct Sample { unsigned long t; float v; };
inline float trend[6];       // 1분마다 전압 (최근 5분)
inline int trendN = 0;
inline unsigned long trendAt = 0;
inline Sample hist[8];
inline int histN = 0;

inline float rawSoc(float v) {
  const int n = sizeof(OCV_V) / sizeof(OCV_V[0]);
  if (v <= OCV_V[0]) return 0;
  if (v >= OCV_V[n - 1]) return 100;
  for (int i = 1; i < n; i++)
    if (v < OCV_V[i]) return OCV_P[i - 1] + (OCV_P[i] - OCV_P[i - 1]) * (v - OCV_V[i - 1]) / (OCV_V[i] - OCV_V[i - 1]);
  return 100;
}
inline float toShown(float soc) {  // 100mAh 여유분을 0%로
  float reserve = RESERVE_MAH / CAPACITY_MAH * 100.0f;
  float p = (soc - reserve) / (100.0f - reserve) * 100.0f;
  return p < 0 ? 0 : (p > 100 ? 100 : p);
}

inline void saveRise() {
  Preferences p;
  p.begin("batt", false);
  p.putFloat("rise", rise);
  p.putFloat("chgMa", chgMa);
  p.end();
}
inline float socNow(float v) { return rawSoc(v); }
inline void startCharge(float socBefore) {
  socIn = socBefore;
  inAt = millis();
}
inline void endCharge() {
  if (socIn >= 0 && inAt) { learnSocIn = socIn; learnHours = (millis() - inAt) / 3600000.0f; outAt = millis(); }
  socIn = -1; inAt = 0;
}

inline void begin() {
  Preferences p;
  p.begin("batt", true);
  rise = p.getFloat("rise", 0.28f);
  chgMa = p.getFloat("chgMa", 300.0f);
  p.end();
  usbIn = false;  // 켜질 때는 모름 → 전압이 계속 오르면 충전 중으로 바꿈 (trend)
}

// CHG 신호는 실측 결과 충전 중에도 1이 나와서 쓰지 않음 (2026-12-15 기록)
inline bool charging() { return usbIn; }
inline bool full() { return false; }  // 완충은 판단할 수단이 없음 → 뺀 뒤의 값으로 확인

// 몇 초 사이 전압이 크게 뛰었는지 보고 충전기 꽂음/뺌 판단 + 그 크기를 보정값으로
inline void detect(unsigned long now) {
  float ref = -1;
  for (int i = 0; i < histN; i++)
    if (now - hist[i].t >= 3000 && now - hist[i].t <= 12000) { ref = hist[i].v; break; }  // 가장 오래된 것
  if (ref < 0) return;
  float d = rawV - ref;
  bool ev = false;
  if (d > JUMP_V && !usbIn) {
    usbIn = true; ev = true;
    rise = constrain(d, 0.08f, 0.5f);
    startCharge(rawSoc(ref + LOAD_COMP));  // 꽂기 직전 전압이 정확한 잔량
    event = "usb_in(+" + String(d, 2) + "V)";
  } else if (d < -JUMP_V && usbIn) {
    usbIn = false; ev = true;
    rise = constrain(-d, 0.08f, 0.5f);
    endCharge();
    event = "usb_out(-" + String(-d, 2) + "V)";
  }
  if (ev) {
    saveRise();
    histN = 0;          // 같은 변화를 두 번 잡지 않게
    volts = rawV;       // 평균값도 바로 새 값으로
    shownMax = -1;
  }
}

// ADC를 8번 읽어 평균 → 지수 평균으로 흔들림을 줄이고, 급변을 확인
inline void update(bool force = false) {
  unsigned long now = millis();
  if (!force && lastAt && now - lastAt < 2000) return;
  lastAt = now;
  long sum = 0;
  int n = 0;
  for (int i = 0; i < 8; i++) {
    int r = exio::adcRaw();
    if (r >= 0) { sum += r; n++; }
    delay(2);
  }
  if (!n) return;
  rawV = batteryVolts((int)(sum / n));
  volts = volts < 0 ? rawV : volts * 0.7f + rawV * 0.3f;
  detect(now);
  if (outAt && now - outAt > 90000) {  // 뺀 지 1분 반: 전압이 안정됨 → 실제로 얼마나 찼는지로 충전 전류 맞춤
    outAt = 0;
    float socOut = rawSoc(volts + LOAD_COMP);
    float gained = socOut - learnSocIn;
    if (learnHours > 0.2f && gained > 5 && socOut < 97) {  // 완충 뒤 오래 꽂혀 있던 경우는 제외
      float ma = gained / 100.0f * CAPACITY_MAH / learnHours;
      ma = constrain(ma, 80.0f, 1500.0f);
      chgMa = chgMa * 0.5f + ma * 0.5f;
      saveRise();
      event = "learn(chg " + String((int)ma) + "mA -> " + String((int)chgMa) + "mA)";
    }
  }
  if (histN == 8) { memmove(hist, hist + 1, sizeof(Sample) * 7); histN = 7; }
  hist[histN++] = {now, rawV};
  // 순간 변화를 놓친 경우(꽂은 채로 켬 등): 5분 동안 계속 오르면 충전 중, 계속 내리면 빠진 것으로
  if (!trendAt || now - trendAt >= 60000) {
    trendAt = now;
    if (trendN == 6) { memmove(trend, trend + 1, sizeof(float) * 5); trendN = 5; }
    trend[trendN++] = volts;
    if (trendN == 6) {
      bool up = true, down = true;
      for (int i = 1; i < 6; i++) { if (trend[i] < trend[i - 1] - 0.001f) up = false; if (trend[i] > trend[i - 1] + 0.001f) down = false; }
      float d = trend[5] - trend[0];
      if (!usbIn && up && d >= 0.012f) { usbIn = true; startCharge(rawSoc(volts - rise + LOAD_COMP)); event = "usb_in(trend +" + String(d, 3) + "V)"; shownMax = -1; trendN = 0; }
      else if (usbIn && down && d <= -0.015f) { usbIn = false; endCharge(); event = "usb_out(trend " + String(d, 3) + "V)"; shownMax = -1; trendN = 0; }
    }
  }
}

// 보여 줄 잔량(%): 0~100, 알 수 없으면 -1
inline int percent() {
  update();
  if (volts < 0) return -1;
  if (full()) return 100;
  if (charging()) {
    // 꽂은 때를 모르면 전압으로 대충: 꽂을 때 뛰는 크기(rise)는 '사용 중 강하 + 충전 상승'이라 강하분은 되돌림
    float s = rawSoc(volts - rise + LOAD_COMP);
    if (socIn >= 0 && inAt) s = socIn + chgMa * ((millis() - inAt) / 3600000.0f) / CAPACITY_MAH * 100.0f;
    float p = toShown(s);
    if (p > 99) p = 99;                       // 충전이 끝나기 전엔 100% 아님
    if (p > shownMax) shownMax = p;           // 충전 중엔 내려가지 않음
    return (int)(shownMax + 0.5f);
  }
  shownMax = -1;
  return (int)(toShown(rawSoc(volts + LOAD_COMP)) + 0.5f);
}

// 짧은 표시용 글자 (OLED 등)
inline String shortText() {
  int p = percent();
  if (p < 0) return "";
  if (full()) return "완충";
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
inline void begin() {}
inline bool full() { return false; }
inline float rise = 0;
inline String event = "";
}  // namespace batt
#endif
