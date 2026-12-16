// 카메라 한 장 찍기 + "보라색 먹통" 자동 복구
// OV5640이 가끔 색 보정·노출이 멈춘 상태로 빠져서, 글자 없이 보라색으로 뿌연 사진만 나온다.
// USB를 다시 꽂으면 풀리던 상태라, 그런 사진이 나오면 카메라를 다시 초기화하고 한 번 더 찍는다.
#pragma once
#include <Arduino.h>
#include "esp_camera.h"
#include "img_converters.h"

void initCamera();  // main.cpp

namespace cam {

inline uint32_t recoveries = 0;
inline bool stuckFail = false;  // 리셋해도 안 풀려서 포기함  // 자동 복구 횟수 (진단용)
inline String lastCheck = "";    // 마지막 검사 결과 (진단용)

// 사진을 1/8 크기로 풀어서 색 평균과 밝기 퍼짐을 본다.
// 보라색 먹통: 빨강·파랑 평균이 초록보다 확연히 높고, 밝기 차이가 거의 없음(글자·경계가 없음).
inline bool looksStuck(camera_fb_t *fb) {
  size_t w = fb->width / 8, h = fb->height / 8;
  if (!w || !h) return false;
  uint8_t *rgb = (uint8_t *)ps_malloc(w * h * 2);
  if (!rgb) return false;
  bool ok = jpg2rgb565(fb->buf, fb->len, rgb, JPG_SCALE_8X);
  if (!ok) { free(rgb); lastCheck = "해석 실패"; return false; }
  // RGB565 바이트 순서를 확신할 수 없어 두 순서로 모두 계산 — 진짜 순서로 읽은 쪽만 보라색·매끈하게 나옴
  bool stuck = false;
  String rep;
  for (int order = 0; order < 2; order++) {
    double sr = 0, sg = 0, sb = 0, sy = 0, syy = 0;
    size_t n = 0;
    for (size_t i = 0; i < w * h; i += 4) {  // 4픽셀마다 하나
      uint8_t b0 = rgb[2 * i], b1 = rgb[2 * i + 1];
      uint16_t c = order == 0 ? ((uint16_t)b0 << 8) | b1 : ((uint16_t)b1 << 8) | b0;
      double r = ((c >> 11) & 0x1F) * 255.0 / 31, g = ((c >> 5) & 0x3F) * 255.0 / 63, b = (c & 0x1F) * 255.0 / 31;
      double y = 0.299 * r + 0.587 * g + 0.114 * b;
      sr += r; sg += g; sb += b; sy += y; syy += y * y; n++;
    }
    if (!n) continue;
    double mr = sr / n, mg = sg / n, mb = sb / n, my = sy / n;
    double sd = sqrt(max(0.0, syy / n - my * my));
    bool st = my > 90 && mr > mg + 15 && mb > mg + 15 && sd < 30;  // 완전 먹통: 밝은 분홍빛 단색
    // 반쯤 먹통: 장면은 보이지만 전체에 연보라색이 뿌옇게 낀 경우 (실제 장면은 이렇게 파랑·빨강이 함께 초록보다 크게 높지 않음)
    st = st || (my > 100 && mb > mg + 30 && mr > mg + 10);
    // 연보라 단색 (빨강이 초록보다 별로 안 높은 경우도 있음 — 실측 사진) : 밋밋하고 파랑이 확 높으면 먹통
    st = st || (my > 70 && sd < 40 && mb > mg + 25);  // 먹통 사진은 밝은 분홍빛 — 어두운 사진을 먹통으로 오인하지 않게 밝기 조건 추가
    stuck = stuck || st;
    rep += String(order ? " | " : "") + "R" + String((int)mr) + " G" + String((int)mg) + " B" + String((int)mb) + " 편차" + String((int)sd);
  }
  free(rgb);
  lastCheck = rep + (stuck ? " → 먹통" : "");
  return stuck;
}

// 크기를 맞추고, 이전 프레임을 버린 뒤 한 장 받는다
inline camera_fb_t *grabRaw(framesize_t fs) {
  sensor_t *s = esp_camera_sensor_get();
  if (!s) return nullptr;
  if (fs != FRAMESIZE_INVALID && fs != s->status.framesize) { s->set_framesize(s, fs); delay(200); }
  camera_fb_t *fb = esp_camera_fb_get();
  if (fb) esp_camera_fb_return(fb);
  fb = esp_camera_fb_get();
  for (int i = 0; i < 2 && !fb; i++) { delay(100); fb = esp_camera_fb_get(); }
  return fb;
}

// 먹통(보라색 사진 또는 프레임이 안 나옴)이면 카메라를 다시 초기화하고 한 번 더 찍음
inline camera_fb_t *grab(framesize_t fs) {
  camera_fb_t *fb = grabRaw(fs);
  if (fb && !looksStuck(fb)) return fb;
  // 먹통(보라색)이면 센서를 하드웨어로 껐다 켜기를 최대 3번. 그래도 안 되면 보라색 사진을 AI에 보내지 않고 실패로
  for (int t = 0; t < 3; t++) {
    if (!fb) lastCheck = "프레임 없음 → 먹통";
    Serial.println("CAM\tSTUCK\t" + lastCheck + "\t→ 다시 초기화 " + String(t + 1));
    if (fb) esp_camera_fb_return(fb);
    esp_camera_deinit();
    boardCameraReset();
    delay(300 + t * 500);  // 갈수록 더 오래 꺼 둠
    initCamera();
    recoveries++;
    delay(700);  // 노출·색 보정이 자리 잡을 시간
    fb = grabRaw(fs);
    if (fb && !looksStuck(fb)) return fb;
  }
  if (fb) esp_camera_fb_return(fb);
  stuckFail = true;
  return nullptr;
}

}  // namespace cam
