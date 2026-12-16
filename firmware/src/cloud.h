// 원격 조작 (ai-cam 페이지) — Supabase를 거쳐 어디서나 조작
//  - 기기는 몇 초마다 aicam_cmds 에서 아직 안 끝난 명령을 하나 가져와 실행한다 (solve·replay·photo·update)
//  - 상태(배터리·Wi-Fi·펌웨어)는 30초마다, 풀이 결과와 사진은 끝날 때마다 aicam_state / 저장소에 올린다
//  - 인증은 기기가 이미 가진 MAGI 계정 토큰을 그대로 쓴다 (표 접근은 행 단위 보안으로 본인 것만)
#pragma once
#include "img_converters.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <time.h>
#include "mbedtls/base64.h"

namespace cloud {

inline unsigned long lastPoll = 0, lastBeat = 0;
inline bool pendingPublish = false;   // 풀이 결과를 올려야 함
inline bool pendingPhoto = false;     // 사진만 올려야 함
inline long pendingCmdId = 0;         // 실행 중인 원격 명령 (끝나면 done 표시)
inline String uid;                    // 토큰 안의 사용자 번호 (사진 경로용)
inline String lastErr;
inline unsigned long okCount = 0;
inline unsigned long lastOkAt = 0;
inline unsigned long reqN = 0, reqMs = 0, reqReused = 0;  // 서버 요청 속도 진단용
inline String netStats() {
  if (!reqN) return "";
  String s = "요청 평균 " + String(reqMs / reqN / 100 / 10.0, 1) + "초 · 연결 재사용 " + String(reqReused) + "/" + String(reqN);
  reqN = reqMs = reqReused = 0;
  return s;
}   // 마지막으로 서버와 통신에 성공한 때

// TLS 연결을 계속 재사용해서 몇 초마다 확인해도 부담을 줄임
inline WiFiClientSecure &tls() {
  static WiFiClientSecure c;
  static bool init = false;
  if (!init) { c.setCACert(ROOT_CAS); init = true; }
  return c;
}

inline String isoNow() {
  time_t t = time(nullptr);
  if (t < 1700000000) return "";
  struct tm tm;
  gmtime_r(&t, &tm);
  char b[32];
  strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &tm);
  return b;
}

// 토큰 가운데 부분(JSON)에서 sub(사용자 번호) 꺼내기
inline void readUid() {
  int a = ai::access.indexOf('.'), b = ai::access.indexOf('.', a + 1);
  if (a < 0 || b < 0) return;
  String p = ai::access.substring(a + 1, b);
  p.replace('-', '+');
  p.replace('_', '/');
  while (p.length() % 4) p += '=';
  size_t olen = 0;
  static unsigned char out[1024];
  if (mbedtls_base64_decode(out, sizeof(out) - 1, &olen, (const unsigned char *)p.c_str(), p.length()) != 0) return;
  out[olen] = 0;
  JsonDocument d;
  if (deserializeJson(d, (const char *)out)) return;
  uid = String(d["sub"] | "");
}

// Supabase에 요청 (401이면 토큰 갱신 후 한 번 더). 반환: HTTP 코드 (<0 연결 실패)
inline int req(const char *method, const String &path, const uint8_t *body, size_t len,
               const char *ctype, const String &extraHeader, String *out) {
  String err;
  for (int attempt = 0; attempt < 2; attempt++) {
    if (!ai::ensureToken(err, attempt > 0)) { lastErr = err; return -100; }
    if (!uid.length()) readUid();
    // HTTPClient는 없어질 때(소멸자) 연결을 끊어 버려서 매번 새로 TLS 연결(수 초)을 맺었음 → 하나를 계속 씀
    static HTTPClient h;
    h.setReuse(true);
    h.setConnectTimeout(5000);   // 인터넷이 느려도 기기 조작이 오래 멈추지 않게
    h.setTimeout(15000);
    bool reused = tls().connected();
    unsigned long rt0 = millis();
    if (!h.begin(tls(), ai::cfg.sbUrl + path)) { lastErr = "주소 오류"; return -101; }
    h.addHeader("apikey", ai::cfg.sbKey);
    h.addHeader("Authorization", "Bearer " + ai::access);
    if (ctype) h.addHeader("Content-Type", ctype);
    int c = extraHeader.indexOf(':');
    if (c > 0) h.addHeader(extraHeader.substring(0, c), extraHeader.substring(c + 1));
    int code = h.sendRequest(method, (uint8_t *)body, len);
    // 204(본문 없음)인데 길이 표시가 없으면 getString()이 '더 올 데이터'를 15초나 기다렸음 → 요청마다 수 초~15초 지연의 원인
    int sz = h.getSize();
    bool noBody = code == 204 || code == 304 || sz == 0;
    if (out) *out = (code > 0 && !noBody) ? h.getString() : "";
    else if (code > 0 && !noBody) {
      if (sz > 0) h.getString();  // 응답을 다 읽어야 연결을 다시 쓸 수 있음
      else tls().stop();          // 길이를 모르는 본문은 안 읽고 연결을 버림 (기다리지 않게)
    }
    h.end();
    reqN++; reqMs += millis() - rt0; if (reused) reqReused++;
    if (code <= 0) tls().stop();  // 끊긴 연결은 버리고 다음에 새로
    if (code == 401 && attempt == 0) continue;
    if (code < 200 || code >= 300) lastErr = String(method) + " " + path.substring(0, 30) + " → " + String(code);
    else { okCount++; lastOkAt = millis(); }
    return code;
  }
  return -102;
}
inline int json(const char *method, const String &path, const String &body, const String &prefer = "", String *out = nullptr) {
  return req(method, path, (const uint8_t *)body.c_str(), body.length(), "application/json",
             prefer.length() ? "Prefer:" + prefer : String(""), out);
}

// 상태 한 줄 올리기 (없으면 만들고 있으면 덮어씀)
inline void putState(JsonDocument &d) {
  String t = isoNow();
  if (t.length()) d["updated_at"] = t;
  String s;
  serializeJson(d, s);
  json("POST", "/rest/v1/aicam_state?on_conflict=user_id", s, "resolution=merge-duplicates,return=minimal");
}

inline void beat(const String &fw, int pct, float volts, bool charging, const char *busy, const String &nets = "", const String &netNote = "") {
  JsonDocument d;
  JsonObject i = d["info"].to<JsonObject>();
  i["fw"] = fw;
  if (pct >= 0) { i["battery"] = pct; i["volts"] = serialized(String(volts, 2)); i["charging"] = charging; }
  i["wifi"] = WiFi.SSID();
  i["rssi"] = WiFi.RSSI();
  i["ip"] = WiFi.localIP().toString();
  if (nets.length()) i["nets"] = nets;
  if (netNote.length()) i["net_note"] = netNote;
  if (cam::lastCheck.length()) i["cam"] = cam::lastCheck + (cam::recoveries ? " · 리셋 " + String(cam::recoveries) + "회" : String(""));
  String ns = netStats();
  if (ns.length()) i["net"] = ns;
  if (busy) d["busy"] = busy; else d["busy"] = nullptr;
  putState(d);
}

inline void setBusy(const char *busy) {
  JsonDocument d;
  if (busy) d["busy"] = busy; else d["busy"] = nullptr;
  putState(d);
}

// 글자 기록(배터리 로그 등)을 aicam_logs 표에 올림
inline bool uploadLog(const String &name, const String &body) {
  JsonDocument d;
  d["name"] = name;
  d["body"] = body;
  String s;
  serializeJson(d, s);
  return json("POST", "/rest/v1/aicam_logs", s, "return=minimal") / 100 == 2;
}

// 원격 페이지용 미리보기: 원본(2048x1536, 수백 KB)을 절반 크기(1024x768)로 줄여 다시 압축 → 약 1/5 크기
// 원본은 AI 풀이에만 씀. 줄이기에 실패하면 원본을 그대로 올림
inline uint8_t *makePreview(size_t &outLen) {
  outLen = 0;
  int w = 0, h = 0;
  // JPEG 머리에서 크기 읽기 (SOF0/SOF2)
  const uint8_t *p = ai::lastImg;
  size_t n = ai::lastImgLen;
  for (size_t i = 2; i + 9 < n;) {
    if (p[i] != 0xFF) { i++; continue; }
    uint8_t m = p[i + 1];
    if (m == 0xC0 || m == 0xC2) { h = (p[i + 5] << 8) | p[i + 6]; w = (p[i + 7] << 8) | p[i + 8]; break; }
    i += 2 + ((p[i + 2] << 8) | p[i + 3]);
  }
  if (w < 1200 || h < 600) return nullptr;  // 이미 작으면 그대로
  int pw = w / 2, ph = h / 2;
  uint8_t *rgb = (uint8_t *)ps_malloc((size_t)pw * ph * 2);
  if (!rgb) return nullptr;
  uint8_t *jpg = nullptr;
  if (jpg2rgb565(ai::lastImg, ai::lastImgLen, rgb, JPG_SCALE_2X) &&
      fmt2jpg(rgb, (size_t)pw * ph * 2, pw, ph, PIXFORMAT_RGB565, 70, &jpg, &outLen)) {
    free(rgb);
    return jpg;
  }
  free(rgb);
  if (jpg) free(jpg);
  outLen = 0;
  return nullptr;
}

inline String lastPhotoNote = "";
inline bool uploadPhoto() {
  if (!ai::lastImg || !ai::lastImgLen || !uid.length()) return false;
  unsigned long t0 = millis();
  size_t pl = 0;
  // 줄이기(다시 압축)는 색이 깨지고 아래 절반이 회색으로 나와서 끔 — 연결 재사용 뒤로는 원본도 몇 초면 올라감
  uint8_t *pv = nullptr;
  unsigned long t1 = millis();
  const uint8_t *buf = pv ? pv : ai::lastImg;
  size_t len = pv ? pl : ai::lastImgLen;
  int code = req("POST", "/storage/v1/object/aicam/" + uid + "/last.jpg", buf, len,
                 "image/jpeg", "x-upsert:true", nullptr);
  if (pv) free(pv);
  lastPhotoNote = String(len / 1024) + "KB, 줄이기 " + String((t1 - t0) / 100 / 10.0, 1) + "초 + 올리기 " + String((millis() - t1) / 100 / 10.0, 1) + "초";
  Serial.println("PHOTO\t" + lastPhotoNote);
  return code >= 200 && code < 300;
}
inline bool photoUploaded = false;  // 이번 풀이 사진을 이미 올렸는지

inline void publishResult(const ai::Result &r) {
  bool photo = photoUploaded || uploadPhoto();
  photoUploaded = false;
  JsonDocument d;
  JsonObject o = d["result"].to<JsonObject>();
  o["num"] = r.num;
  o["ok"] = r.ok;
  o["answer"] = r.answer;
  o["model"] = r.model;
  o["err"] = r.err;
  o["ms"] = r.ms;
  o["raw"] = r.raw;
  o["at"] = isoNow();
  if (photo) o["photo"] = uid + "/last.jpg";
  d["result_seq"] = (long)time(nullptr);
  d["busy"] = nullptr;
  putState(d);
}

// 실행 중인 명령의 인자를 비움 (Wi-Fi 비밀번호 같은 것을 서버에 남기지 않게)
inline void scrubArg() {
  if (!pendingCmdId) return;
  json("PATCH", "/rest/v1/aicam_cmds?id=eq." + String(pendingCmdId), "{\"arg\":{}}", "return=minimal");
}

inline void finishCmd(const String &note) {
  if (!pendingCmdId) return;
  JsonDocument d;
  d["done_at"] = isoNow();
  d["result"]["note"] = note;
  String s;
  serializeJson(d, s);
  json("PATCH", "/rest/v1/aicam_cmds?id=eq." + String(pendingCmdId), s, "return=minimal");
  pendingCmdId = 0;
}

// 다음 명령 하나 가져오기. 있으면 cmd·arg를 채우고 true
inline bool fetchCmd(String &cmd, JsonDocument &arg) {
  String out;
  int code = json("GET", "/rest/v1/aicam_cmds?select=id,cmd,arg&done_at=is.null&taken_at=is.null&order=id.desc&limit=1", "", "", &out);
  if (code != 200) return false;
  JsonDocument d;
  if (deserializeJson(d, out) || !d.is<JsonArray>() || !d.size()) return false;
  pendingCmdId = d[0]["id"] | 0L;
  cmd = String(d[0]["cmd"] | "");
  arg.set(d[0]["arg"]);
  // (여러 번 눌러 쌓인 이전 명령은 원격 페이지가 보낼 때 취소함 → 요청 하나 절약)
  JsonDocument t;
  t["taken_at"] = isoNow();
  String s;
  serializeJson(t, s);
  json("PATCH", "/rest/v1/aicam_cmds?id=eq." + String(pendingCmdId), s, "return=minimal");
  return pendingCmdId != 0;
}

}  // namespace cloud
