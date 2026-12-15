// 0.91인치 OLED (SSD1306 128x32, I2C 주소 0x3C) — 연결돼 있을 때만 사용
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include "board.h"

namespace oled {
#if defined(BOARD_WAVESHARE_S3CAM)
U8G2_SSD1306_128X32_UNIVISION_F_HW_I2C d(U8G2_R0, U8X8_PIN_NONE, PIN_I2C_SCL, PIN_I2C_SDA);
#else
U8G2_SSD1306_128X32_UNIVISION_F_HW_I2C d(U8G2_R0);
#endif
bool ok = false;

inline void begin() {
  Wire.beginTransmission(0x3C);
  ok = Wire.endTransmission() == 0;
  Serial.printf("OLED\t%s\n", ok ? "OK" : "NONE");
  if (!ok) return;
  d.setBusClock(100000);  // 카메라·확장칩과 같은 선을 쓰므로 느린 속도로 맞춤
  d.begin();
  d.enableUTF8Print();
  d.setFont(u8g2_font_unifont_t_korean2);  // 16px 한글 → 두 줄
}

// 두 줄 표시 (각 줄 16px)
inline void show(const String &line1, const String &line2 = "") {
  if (!ok) return;
  d.clearBuffer();
  d.setCursor(0, 14);
  d.print(line1);
  d.setCursor(0, 31);
  d.print(line2);
  d.sendBuffer();
}

// 정답처럼 짧은 글자를 크게 표시
inline void big(const String &small, const String &large) {
  if (!ok) return;
  d.clearBuffer();
  d.setFont(u8g2_font_unifont_t_korean2);
  d.setCursor(0, 14);
  d.print(small);
  bool ascii = true;
  for (unsigned i = 0; i < large.length(); i++) if ((uint8_t)large[i] >= 0x80) ascii = false;
  if (ascii && large.length() <= 8) {
    d.setFont(u8g2_font_logisoso16_tr);
    d.drawStr(0, 32, large.c_str());
  } else {
    d.setCursor(0, 31);
    d.print(large);
  }
  d.setFont(u8g2_font_unifont_t_korean2);
  d.sendBuffer();
}

inline void off() {
  if (ok) { d.clearBuffer(); d.sendBuffer(); }
}
}  // namespace oled
