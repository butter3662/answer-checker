// BOOT 옆 LED로 상태·정답을 알려 주는 깜빡임 엔진
// - 별도 작업(FreeRTOS task)에서 10ms마다 돌아서, 풀이 요청처럼 오래 걸리는 동안에도 깜빡임이 이어진다.
// - 패턴은 (켜짐/꺼짐, 시간ms) 단계의 목록이고, 반복(loop)하거나 한 번만 재생한다.
//
// 정답 표시 순서 (사용자 지정)
//  (2) 끝남 알림: 1.5초 동안 5번 점멸(150ms 켜짐/150ms 꺼짐) → 2초 대기
//  0이거나 음수면: 1초 동안 4번 점멸(125/125) → 2초 대기 → 절댓값 표시
//  (3) 각 자리: 2Hz 점멸(250ms 켜짐/250ms 꺼짐)을 숫자만큼, 0은 1초 동안 켜짐 1번
//  (4) 자리 사이: 2초 대기
//  정수로 읽을 수 없는 답·문제 없음·오류: 1초 켜짐/0.5초 꺼짐 × 3
#pragma once
#include <Arduino.h>
#include <vector>

namespace ledui {

struct Step { bool on; uint16_t ms; };

inline SemaphoreHandle_t mux = nullptr;
inline volatile bool idleOk = false;
inline unsigned long quietSince = 0;  // 마지막 신호가 끝난 때  // 메인이 '아무것도 안 하는 중'일 때만 켬
inline std::vector<Step> steps;
inline bool looping = false;
inline size_t idx = 0;
inline unsigned long stepAt = 0;
inline int applied = -1;
inline volatile bool forced = false;   // 패턴 없이 고정 켜짐/꺼짐
inline volatile bool forcedOn = false;

inline void apply(bool on) {
  if ((int)on == applied) return;
  applied = on;
  ledSet(on);
}

inline void task(void *) {
  for (;;) {
    xSemaphoreTake(mux, portMAX_DELAY);
    bool want = false;
    if (forced) want = forcedOn;
    else if (steps.empty() && idleOk && millis() - quietSince > 4000) want = millis() % 4000 < 40;  // 다른 신호가 끝나고 4초 뒤부터  // 쉬는 중일 때만 '켜져 있음' 깜빡임
    else if (!steps.empty()) {
      unsigned long now = millis();
      while (idx < steps.size() && now - stepAt >= steps[idx].ms) {
        stepAt += steps[idx].ms;
        idx++;
        if (idx >= steps.size() && looping) idx = 0;
      }
      if (idx < steps.size()) want = steps[idx].on;
      else { steps.clear(); want = false; quietSince = now; }  // 한 번 재생이 끝나면 꺼짐
    }
    xSemaphoreGive(mux);
    apply(want);
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

inline void begin() {
  if (mux) return;
  mux = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(task, "ledui", 3072, nullptr, 2, nullptr, 1);
}

inline void play(const std::vector<Step> &s, bool loop) {
  xSemaphoreTake(mux, portMAX_DELAY);
  steps = s;
  looping = loop;
  quietSince = millis();
  idx = 0;
  stepAt = millis();
  forced = false;
  xSemaphoreGive(mux);
}
// 켜져서 쉬는 중: 4초마다 아주 짧게 한 번 깜빡 (꺼져 있는지 켜져 있는지 구분용)
inline void off() { play({}, false); }
// 켜짐 신호: 1초 동안 계속 켜짐
inline void hello() { play({{true, 1000}, {false, 300}}, false); delay(1300); }
inline void solid(bool on) {
  xSemaphoreTake(mux, portMAX_DELAY);
  steps.clear();
  forced = true;
  forcedOn = on;
  xSemaphoreGive(mux);
}
inline bool playing() {
  xSemaphoreTake(mux, portMAX_DELAY);
  bool p = !steps.empty();
  xSemaphoreGive(mux);
  return p;
}

inline void add(std::vector<Step> &s, bool on, uint16_t ms) { s.push_back({on, ms}); }
inline void blinks(std::vector<Step> &s, int n, uint16_t onMs, uint16_t offMs) {
  for (int i = 0; i < n; i++) { add(s, true, onMs); add(s, false, offMs); }
}

// 패턴들
inline void shooting() { std::vector<Step> s; blinks(s, 1, 125, 125); play(s, true); }   // 4Hz: 카메라 내리면 안 됨
inline void computing() { std::vector<Step> s; add(s, false, 1000); add(s, true, 1000); play(s, true); }  // 주기 2초
inline void connecting() { std::vector<Step> s; blinks(s, 1, 150, 150); play(s, true); }
inline void portal() { std::vector<Step> s; blinks(s, 1, 700, 700); play(s, true); }
inline void fail() { std::vector<Step> s; blinks(s, 3, 1000, 500); play(s, false); }

// 정답 글자가 정수인지 확인 (앞뒤 공백 허용, 맨 앞 '-' 허용, 숫자 최대 6자리)
inline bool parseInt(const String &a, bool &neg, String &digits) {
  String t = a;
  t.trim();
  t.replace("−", "-");  // 유니코드 빼기 기호
  neg = false;
  if (t.startsWith("-")) { neg = true; t = t.substring(1); t.trim(); }
  if (!t.length() || t.length() > 6) return false;
  for (size_t i = 0; i < t.length(); i++) if (!isdigit((unsigned char)t[i])) return false;
  while (t.length() > 1 && t[0] == '0') t = t.substring(1);  // 앞의 0 제거
  digits = t;
  if (t == "0") neg = false;
  return true;
}

// 정답 표시: 정수가 아니면 실패 신호. 반환값 = 정답으로 표시했는지
// intro=false: 다시 보기 — 처음의 5번 점멸은 빼고 2초 대기부터
inline bool answer(const String &a, bool intro = true) {
  bool neg;
  String d;
  if (!parseInt(a, neg, d)) { fail(); return false; }
  std::vector<Step> s;
  if (intro) blinks(s, 5, 150, 150);  // (2) 끝남 알림 1.5초 (다시 보기 땐 생략)
  add(s, false, 2000);             //     2초 대기
  if (neg || d == "0") {           // 0 또는 음수 표시
    blinks(s, 4, 125, 125);        //     1초 동안 4번
    add(s, false, 2000);
  }
  for (size_t i = 0; i < d.length(); i++) {
    int n = d[i] - '0';
    if (n == 0) { add(s, true, 1000); add(s, false, 250); }  // 0 = 1초 켜짐 1번
    else blinks(s, n, 250, 250);                              // (3) 2Hz로 숫자만큼
    if (i + 1 < d.length()) add(s, false, 2000);              // (4) 자리 사이 2초
  }
  play(s, false);
  return true;
}

}  // namespace ledui
