// 배터리 기록 — 나중에 잔량 계산을 맞추기 위한 자료
// /batt.csv 에 한 줄씩 남김 (플래시에 바로 저장 → 전원이 갑자기 꺼져도 그때까지는 남음)
//  - 1분마다: 전압·CHG·잔량
//  - 바로바로: CHG 상태가 바뀔 때(충전기 꽂음/뺌 추정), 전압이 5초 만에 0.12V 넘게 뛸 때, 켜질 때, 끌 때
// 열: 시각, 켜진 뒤 초, 전압(V), CHG 1이 나온 횟수(/20), 표시 잔량(%), 사건
#pragma once
#include <Arduino.h>
#include <LittleFS.h>
#include <time.h>

namespace battlog {

static const char *PATH = "/batt.csv";
static const char *OLD = "/batt_old.csv";
static const size_t MAX_BYTES = 300 * 1024;

inline bool ok = false;
inline float lastV = -1;
inline int lastOnes = -2;
inline unsigned long lastFast = 0, lastMinute = 0;

inline String nowStr() {
  time_t t = time(nullptr);
  if (t < 1700000000) return "";  // 아직 인터넷 시각을 못 받음
  struct tm tm;
  localtime_r(&t, &tm);
  char b[24];
  strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tm);
  return b;
}

inline void begin() {
  ok = LittleFS.begin(true);
  if (ok && !LittleFS.exists(PATH)) {
    File f = LittleFS.open(PATH, "w");
    if (f) { f.println("time,uptime_s,volts,chg_ones,pct,event"); f.close(); }
  }
}

inline void write(float v, int ones, int pct, const char *event) {
  if (!ok) return;
  File f = LittleFS.open(PATH, "a");
  if (!f) return;
  if (f.size() > MAX_BYTES) {  // 너무 커지면 예전 파일로 넘기고 새로 시작
    f.close();
    LittleFS.remove(OLD);
    LittleFS.rename(PATH, OLD);
    f = LittleFS.open(PATH, "w");
    if (!f) return;
    f.println("time,uptime_s,volts,chg_ones,pct,event");
  }
  f.printf("%s,%lu,%.3f,%d,%d,%s\n", nowStr().c_str(), millis() / 1000, v, ones, pct, event);
  f.close();
}

// 지금 값으로 한 줄
inline void mark(const char *event) {
  batt::update(true);
  write(batt::volts, chgOnes(), batt::percent(), event);
}

// loop에서 부름: 5초마다 빠른 확인, 1분마다 기록
inline void poll() {
  if (!ok) return;
  unsigned long now = millis();
  if (lastFast && now - lastFast < 5000) return;
  lastFast = now;
  batt::update(true);
  float v = batt::volts;
  int ones = chgOnes();
  const char *ev = nullptr;
  if (lastOnes >= 0 && ones >= 0 && ((ones == 0) != (lastOnes == 0))) ev = ones == 0 ? "chg_on" : "chg_off";
  else if (lastV > 0 && v > 0 && fabsf(v - lastV) > 0.12f) ev = v > lastV ? "jump_up" : "jump_down";
  if (ev || !lastMinute || now - lastMinute >= 60000) {
    write(v, ones, batt::percent(), ev ? ev : "");
    lastMinute = now;
  }
  lastV = v;
  lastOnes = ones;
}

inline void clear() {
  LittleFS.remove(PATH);
  LittleFS.remove(OLD);
  begin();
}

}  // namespace battlog
