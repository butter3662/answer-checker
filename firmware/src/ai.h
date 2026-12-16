// AI 풀이: 개인 서버(pi-gateway → FreeLLMAPI)에 사진을 보내 정답을 받아 옴
//  - 게이트웨이는 Supabase 로그인 토큰이 있어야 통과 → 기기는 한 번 로그인한 뒤 refresh 토큰만 저장
//  - 비밀번호는 저장하지 않음
#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include "esp_camera.h"
#include "root_cas.h"

namespace ai {

// 기본값 — 모두 이미 공개된 값(공개 저장소 MAGI에 들어 있는 주소·공개 키). 비밀 값은 기기에만 저장
static const char *DEF_GW = "https://butter3662.tailaf9929.ts.net";
static const char *DEF_MODEL = "gemini:auto";  // 쓸 수 있는 gemini 모델을 성능순으로 차례로 시도
static const char *GEMINI_AUTO = "gemini:auto";
static const char *DEF_SB_URL = "https://ictjkqbbcaigdvlysdaw.supabase.co";
static const char *DEF_SB_KEY = "sb_publishable_C7jZEKJn_nF2Y3Ngq5f80Q_RA5Wrfux";

struct Cfg {
  String gw, model, sbUrl, sbKey, refresh, email;
} cfg;
String access;
unsigned long accessUntil = 0;

inline void load() {
  Preferences p;
  p.begin("ai", true);
  cfg.gw = p.getString("gw", DEF_GW);
  cfg.model = p.getString("model", DEF_MODEL);
  cfg.sbUrl = p.getString("sbu", DEF_SB_URL);
  cfg.sbKey = p.getString("sbk", DEF_SB_KEY);
  cfg.refresh = p.getString("rt", "");
  cfg.email = p.getString("em", "");
  bool migrated = p.getBool("mig2", false);
  p.end();
  if (!migrated) {  // 0.4.0: 기존 설정(auto:smart, 단일 gemini)을 gemini 자동 순서로 한 번 바꿈
    cfg.model = GEMINI_AUTO;
    Preferences w;
    w.begin("ai", false);
    w.putString("model", cfg.model);
    w.putBool("mig2", true);
    w.end();
  }
}
inline void save() {
  Preferences p;
  p.begin("ai", false);
  p.putString("gw", cfg.gw);
  p.putString("model", cfg.model);
  p.putString("sbu", cfg.sbUrl);
  p.putString("sbk", cfg.sbKey);
  p.putString("rt", cfg.refresh);
  p.putString("em", cfg.email);
  p.end();
}
inline bool loggedIn() { return cfg.refresh.length() > 0; }

// Supabase 토큰 요청 (password 또는 refresh_token)
inline bool tokenReq(const char *grant, const String &body, String &err) {
  WiFiClientSecure c;
  c.setCACert(ROOT_CAS);
  HTTPClient h;
  h.setConnectTimeout(15000);
  h.setTimeout(20000);
  if (!h.begin(c, cfg.sbUrl + "/auth/v1/token?grant_type=" + grant)) { err = "로그인 서버 주소 오류"; return false; }
  h.addHeader("apikey", cfg.sbKey);
  h.addHeader("Content-Type", "application/json");
  int code = h.POST(body);
  String r = h.getString();
  h.end();
  JsonDocument d;
  if (deserializeJson(d, r)) { err = "로그인 응답을 읽지 못함 (HTTP " + String(code) + ")"; return false; }
  if (code != 200) {
    const char *m = d["error_description"] | (const char *)nullptr;
    if (!m) m = d["msg"] | (const char *)nullptr;
    if (!m) m = d["message"] | "알 수 없는 오류";
    err = String(m) + " (HTTP " + String(code) + ")";
    if (code == 400 || code == 401) { if (String(grant) == "refresh_token") { cfg.refresh = ""; save(); } }
    return false;
  }
  access = d["access_token"].as<String>();
  cfg.refresh = d["refresh_token"].as<String>();
  int exp = d["expires_in"] | 3600;
  accessUntil = millis() + (unsigned long)(exp > 120 ? exp - 60 : exp) * 1000UL;
  const char *em = d["user"]["email"] | (const char *)nullptr;
  if (em) cfg.email = em;
  save();
  return true;
}

inline bool login(const String &email, const String &pw, String &err) {
  JsonDocument d;
  d["email"] = email;
  d["password"] = pw;
  String b;
  serializeJson(d, b);
  return tokenReq("password", b, err);
}
inline void logout() {
  cfg.refresh = "";
  cfg.email = "";
  access = "";
  save();
}
inline bool ensureToken(String &err, bool force = false) {
  if (!force && access.length() && (long)(accessUntil - millis()) > 0) return true;
  if (!loggedIn()) { err = "로그인이 필요해요 (설정 페이지)"; return false; }
  JsonDocument d;
  d["refresh_token"] = cfg.refresh;
  String b;
  serializeJson(d, b);
  return tokenReq("refresh_token", b, err);
}

// 개인 서버에서 지금 쓸 수 있는 모델 이름 목록 (줄바꿈으로 구분)
inline String listModels(String &err) {
  if (!ensureToken(err)) return "";
  String out;
  for (int attempt = 0; attempt < 2; attempt++) {
    WiFiClientSecure c;
    c.setCACert(ROOT_CAS);
    HTTPClient h;
    h.setConnectTimeout(15000);
    h.setTimeout(30000);
    if (!h.begin(c, cfg.gw + "/v1/models?available=true")) { err = "서버 주소 오류"; return ""; }
    h.addHeader("Authorization", "Bearer " + access);
    int code = h.GET();
    if (code == 401 && attempt == 0) { h.end(); if (!ensureToken(err, true)) return ""; continue; }
    if (code != 200) { err = "HTTP " + String(code); h.end(); return ""; }
    JsonDocument filter;
    filter["data"][0]["id"] = true;
    JsonDocument d;
    // getStream()은 chunked 응답의 조각 길이 줄까지 그대로 줘서 해석이 조용히 실패함 → getString()으로 받음
    String body = h.getString();
    h.end();
    DeserializationError e = deserializeJson(d, body, DeserializationOption::Filter(filter));
    if (e) { err = String("목록 해석 실패: ") + e.c_str(); return ""; }
    for (JsonVariant m : d["data"].as<JsonArray>()) {
      const char *id = m["id"] | "";
      if (*id) { out += id; out += "\n"; }
    }
    if (!out.length()) err = "모델 0개 (응답 " + String(body.length()) + "바이트: " + body.substring(0, 80) + ")";
    return out;
  }
  return out;
}

// 앞부분 글자 + JPEG를 base64로 바꾼 글자 + 뒷부분 글자를 차례로 내보내는 스트림 (큰 문자열을 만들지 않음)
class B64BodyStream : public Stream {
 public:
  B64BodyStream(const String &pre, const uint8_t *buf, size_t n, const String &suf)
      : pre_(pre), buf_(buf), n_(n), suf_(suf), b64_(((n + 2) / 3) * 4) { total_ = pre_.length() + b64_ + suf_.length(); }
  size_t total() const { return total_; }
  int available() override { return (int)(total_ - pos_); }
  int read() override { return pos_ < total_ ? at(pos_++) : -1; }
  int peek() override { return pos_ < total_ ? at(pos_) : -1; }
  size_t readBytes(char *b, size_t len) {
    size_t k = 0;
    while (k < len && pos_ < total_) b[k++] = (char)at(pos_++);
    return k;
  }
  size_t write(uint8_t) override { return 0; }
  void flush() override {}

 private:
  int at(size_t i) const {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (i < pre_.length()) return (uint8_t)pre_[i];
    i -= pre_.length();
    if (i < b64_) {
      size_t g = i / 4, k = i % 4, s = g * 3;
      uint32_t v = (uint32_t)buf_[s] << 16;
      if (s + 1 < n_) v |= (uint32_t)buf_[s + 1] << 8;
      if (s + 2 < n_) v |= buf_[s + 2];
      if (k == 2 && s + 1 >= n_) return '=';
      if (k == 3 && s + 2 >= n_) return '=';
      return T[(v >> (18 - 6 * k)) & 63];
    }
    i -= b64_;
    return (uint8_t)suf_[i];
  }
  const String &pre_;
  const uint8_t *buf_;
  size_t n_;
  const String &suf_;
  size_t b64_, total_ = 0, pos_ = 0;
};

struct Result {
  bool ok = false;
  int num = 0;
  String answer, model, err;
  String raw;  // 모델이 쓴 전체 풀이 (웹에서 확인용, 앞부분만)
  unsigned long ms = 0;
  size_t imgBytes = 0;
};

// 사진 촬영 (2048x1536) → PSRAM에 복사본을 만들어 돌려줌
inline uint8_t *captureCopy(size_t &len, String &err, framesize_t fs = FRAMESIZE_QXGA) {
  sensor_t *s = esp_camera_sensor_get();
  if (!s) { err = "카메라 없음"; return nullptr; }
  cam::stuckFail = false;
  camera_fb_t *fb = cam::grab(fs);
  if (!fb) { err = cam::stuckFail ? "카메라 먹통(보라색) — 리셋 3번에도 안 풀림, 전원을 껐다 켜 주세요" : "촬영 실패"; return nullptr; }
  uint8_t *copy = (uint8_t *)ps_malloc(fb->len);
  if (!copy) { esp_camera_fb_return(fb); err = "메모리 부족"; return nullptr; }
  memcpy(copy, fb->buf, fb->len);
  len = fb->len;
  esp_camera_fb_return(fb);
  return copy;
}

// 풀이 없이 답만 쓰게 하면 정확도가 크게 떨어져서, 문제를 옮겨 적고 → 풀고 → 검산한 뒤
// 마지막 줄에 "최종답: …"을 쓰게 한다. 기기는 그 줄만 화면에 보여 준다.
inline String promptFor(int num) {
  String n = String(num);
  return "이 사진은 한국 시험지다. 사진 속 " + n + "번 문제를 풀어라.\n"
         "1) 먼저 " + n + "번 문제의 식, 조건, 선택지를 사진에 보이는 그대로 정확히 옮겨 적어라. "
         "분수·지수·부등호·괄호를 특히 주의해서 읽어라.\n"
         "2) 단계별로 풀어라.\n"
         "3) 구한 답을 조건에 다시 넣어 검산하라.\n"
         "4) 맨 마지막 줄에 '최종답: X' 형식으로 한 줄만 써라. 객관식이면 X는 선택지 번호 숫자 하나(예: 최종답: 3), "
         "주관식이면 X는 최종 값(예: 최종답: 15).\n" +
         n + "번 문제가 사진에 없거나 읽을 수 없으면 마지막 줄에 '최종답: 없음'이라고 써라.";
}

// 모델 답에서 "최종답:" 뒤만 깔끔하게 남김 (없으면 마지막 줄)
inline String cleanAnswer(String a) {
  a.replace("\r", "");
  a.replace("**", "");
  a.trim();
  int k = a.lastIndexOf("최종답");
  if (k >= 0) {
    a = a.substring(k + String("최종답").length());
    int nl = a.indexOf('\n');
    if (nl >= 0) a = a.substring(0, nl);
    a.replace(":", "");
  } else {
    int nl = a.lastIndexOf('\n');
    if (nl >= 0) a = a.substring(nl + 1);
    a.replace("정답:", "");
    a.replace("답:", "");
  }
  a.replace("$", "");
  a.replace("\\boxed{", "");
  a.replace("\\displaystyle", "");
  a.replace("\\left", ""); a.replace("\\right", "");
  a.replace("\\cdot", "·"); a.replace("\\times", "×"); a.replace("\\pi", "π"); a.replace("\\pm", "±");
  // \frac{a}{b} → a/b,  \sqrt{a} → √a  (중첩은 바깥부터 한 겹씩)
  for (int guard = 0; guard < 8; guard++) {
    int f = a.indexOf("\\frac{");
    if (f < 0) f = a.indexOf("\\dfrac{");
    if (f < 0) break;
    int s1 = a.indexOf('{', f), e1 = a.indexOf('}', s1);
    int s2 = e1 >= 0 ? a.indexOf('{', e1) : -1, e2 = s2 >= 0 ? a.indexOf('}', s2) : -1;
    if (e1 < 0 || s2 != e1 + 1 || e2 < 0) break;
    String num = a.substring(s1 + 1, e1), den = a.substring(s2 + 1, e2);
    a = a.substring(0, f) + num + "/" + den + a.substring(e2 + 1);
  }
  a.replace("\\sqrt", "√");
  a.replace("{", ""); a.replace("}", "");
  a.replace("\\", "");
  a.trim();
  if (a.length() > 40) a = a.substring(0, 40);
  return a;
}

// ---------- gemini 모델 성능순 정렬 ----------
// 순서 기준: 큰 세대(3.x > 2.x) → 등급(pro > flash > flash-lite) → 작은 버전(3.8 > 3.6) → 이름이 짧은 것(정식판 우선)
// 사진을 못 읽거나 대화용이 아닌 모델(이미지 생성·음성·임베딩·실시간)은 뺀다.
struct MRank { String id; int major = 0, minor = 0, tier = 0; };

inline bool parseGemini(const String &id, MRank &m) {
  String s = id;
  s.toLowerCase();
  int k = s.indexOf("gemini-");
  if (k < 0) return false;
  const char *bad[] = {"image", "tts", "embed", "live", "audio", "robotics", "computer-use", "veo", "imagen"};
  for (const char *b : bad) if (s.indexOf(b) >= 0) return false;
  int i = k + 7;
  if (i >= (int)s.length() || !isdigit(s[i])) return false;
  m.major = 0;
  while (i < (int)s.length() && isdigit(s[i])) m.major = m.major * 10 + (s[i++] - '0');
  m.minor = 0;
  if (i < (int)s.length() && s[i] == '.') {
    i++;
    while (i < (int)s.length() && isdigit(s[i])) m.minor = m.minor * 10 + (s[i++] - '0');
  }
  if (s.indexOf("lite") >= 0) m.tier = 1;
  else if (s.indexOf("pro") >= 0 || s.indexOf("ultra") >= 0) m.tier = 3;
  else if (s.indexOf("flash") >= 0) m.tier = 2;
  else m.tier = 2;
  m.id = id;
  return true;
}
inline bool betterThan(const MRank &a, const MRank &b) {
  if (a.major != b.major) return a.major > b.major;
  if (a.tier != b.tier) return a.tier > b.tier;
  if (a.minor != b.minor) return a.minor > b.minor;
  return a.id.length() < b.id.length();
}

inline String geminiOrder;            // 쉼표로 이은 성능순 목록
inline unsigned long geminiOrderAt = 0;

// 서버에서 지금 쓸 수 있는 모델 목록을 받아 gemini만 성능순으로 정렬 (실패하면 지난번 목록 사용)
inline String refreshGeminiOrder(String &err) {
  String l = listModels(err);
  MRank arr[40];
  int n = 0;
  int st = 0;
  while (st < (int)l.length() && n < 40) {
    int nl = l.indexOf('\n', st);
    if (nl < 0) nl = l.length();
    String id = l.substring(st, nl);
    id.trim();
    st = nl + 1;
    MRank m;
    if (!id.length() || !parseGemini(id, m)) continue;
    int j = n++;
    while (j > 0 && betterThan(m, arr[j - 1])) { arr[j] = arr[j - 1]; j--; }  // 끼워 넣기 정렬
    arr[j] = m;
  }
  String out;
  for (int i = 0; i < n; i++) { if (i) out += ","; out += arr[i].id; }
  Preferences p;
  if (out.length()) {
    geminiOrder = out;
    geminiOrderAt = millis();
    p.begin("ai", false); p.putString("gorder", out); p.end();
  } else {
    if (!err.length()) err = "목록에 gemini 모델이 없음";
    p.begin("ai", true); geminiOrder = p.getString("gorder", ""); p.end();
  }
  return geminiOrder;
}

// 이번 풀이에서 차례로 시도할 모델들
inline String noVision = ",";  // 사진을 못 받는다고 거절한(HTTP 422) 모델 — 다음부턴 건너뜀
inline int candidates(String *out, int maxN, String &note) {
  String src;
  if (cfg.model == GEMINI_AUTO) {
    if (!geminiOrder.length() || millis() - geminiOrderAt > 6UL * 3600 * 1000) {
      String e;
      refreshGeminiOrder(e);
      if (e.length()) note = "목록 갱신 실패(" + e + ") — 지난 목록 사용";
    }
    src = geminiOrder;
  } else {
    src = cfg.model;  // 직접 쓴 모델 (쉼표로 여러 개 가능)
  }
  int n = 0, st = 0;
  while (st < (int)src.length() && n < maxN) {
    int c = src.indexOf(',', st);
    if (c < 0) c = src.length();
    String m = src.substring(st, c);
    m.trim();
    if (m.length() && noVision.indexOf("," + m + ",") < 0) out[n++] = m;
    st = c + 1;
  }
  return n;
}

inline void (*onCaptured)() = nullptr;
inline uint8_t *lastImg = nullptr;  // 마지막으로 찍은 사진 (PSRAM)
inline size_t lastImgLen = 0;

inline Result solve(int num) {
  Result r;
  r.num = num;
  unsigned long t0 = millis();
  if (WiFi.status() != WL_CONNECTED) { r.err = "Wi-Fi 연결 안 됨"; return r; }
  if (!ensureToken(r.err)) return r;

  String cands[8], note;
  int nc = candidates(cands, 8, note);
  if (!nc) { r.err = "쓸 수 있는 gemini 모델이 없어요" + (note.length() ? " — " + note : String("")); return r; }

  size_t len = 0;
  uint8_t *img = captureCopy(len, r.err);
  if (!img) return r;
  // 원격 페이지용으로 바로 보관 (풀이를 기다리지 않고 미리보기를 먼저 올림)
  if (lastImg) free(lastImg);
  lastImg = img;
  lastImgLen = len;
  if (onCaptured) onCaptured();  // 사진을 다 받음 → 이제 카메라를 내려도 됨
  r.imgBytes = len;

  String tried;  // 실패한 모델과 이유
  for (int ci = 0; ci < nc; ci++) {
    if (ci > 0 && millis() - t0 > 240000) { tried += " / 시간 초과로 중단"; break; }  // 전체 4분까지만
    const String &model = cands[ci];
    oled::show(String(num) + "번 풀이 중", model.substring(0, 16));
    // 요청 본문: 이미지 자리만 비워 두고 JSON을 만든 뒤, 그 자리를 base64로 채움
    JsonDocument d;
    d["model"] = model;
    d["max_tokens"] = 16000;
    JsonArray msgs = d["messages"].to<JsonArray>();
    JsonObject m = msgs.add<JsonObject>();
    m["role"] = "user";
    JsonArray content = m["content"].to<JsonArray>();
    JsonObject t = content.add<JsonObject>();
    t["type"] = "text";
    t["text"] = promptFor(num);
    JsonObject im = content.add<JsonObject>();
    im["type"] = "image_url";
    im["image_url"]["url"] = "@@IMG@@";
    String full;
    serializeJson(d, full);
    int at = full.indexOf("@@IMG@@");
    String pre = full.substring(0, at) + "data:image/jpeg;base64,";
    String suf = full.substring(at + 7);

    String why;      // 이 모델이 실패한 이유 (비어 있으면 성공)
    bool done = false;
    for (int attempt = 0; attempt < 2; attempt++) {
      WiFiClientSecure c;
      c.setCACert(ROOT_CAS);
      HTTPClient h;
      h.setConnectTimeout(15000);
      h.setTimeout(65000);  // HTTPClient는 uint16_t(최대 65535ms)
      if (!h.begin(c, cfg.gw + "/v1/chat/completions")) { why = "서버 주소 오류"; break; }
      h.addHeader("Content-Type", "application/json");
      h.addHeader("Authorization", "Bearer " + access);
      const char *keep[] = {"x-served-model"};
      h.collectHeaders(keep, 1);
      B64BodyStream body(pre, img, len, suf);
      Serial.printf("AI\tSEND\t%s\t%u bytes\n", model.c_str(), (unsigned)body.total());
      int code = h.sendRequest("POST", &body, body.total());
      String resp = code > 0 ? h.getString() : "";
      String served = h.header("x-served-model");
      h.end();
      Serial.printf("AI\tHTTP\t%s\t%d\t%u bytes\n", model.c_str(), code, (unsigned)resp.length());
      if (code == 401 && attempt == 0) {  // 토큰 만료 → 갱신 후 같은 모델로 한 번 더
        if (!ensureToken(r.err, true)) { why = "로그인 갱신 실패"; break; }
        continue;
      }
      if (code <= 0) { why = HTTPClient::errorToString(code); break; }
      JsonDocument rd;
      if (deserializeJson(rd, resp)) { why = "응답 해석 실패 HTTP " + String(code); break; }
      if (code != 200) {
        const char *e = rd["error"]["message"] | (const char *)nullptr;
        if (!e) e = rd["error"] | (const char *)nullptr;
        why = "HTTP " + String(code) + (e ? String(" ") + String(e).substring(0, 60) : String(""));
        break;
      }
      String ans = rd["choices"][0]["message"]["content"] | "";
      String fin = rd["choices"][0]["finish_reason"] | "";
      String a2 = cleanAnswer(ans);
      if (!a2.length()) { why = "빈 답변"; break; }
      // '최종답:' 줄이 없으면 풀이 도중에 잘린 것 (중간 문장을 답으로 보여 주면 안 됨) → 다음 모델로
      if (ans.indexOf("최종답") < 0) {
        why = fin == "length" ? "답이 길이 제한에서 잘림" : "최종답 줄 없음";
        if (!r.raw.length()) r.raw = ans.length() > 3000 ? ans.substring(0, 3000) : ans;
        break;
      }
      r.raw = ans.length() > 3000 ? ans.substring(0, 3000) : ans;
      r.answer = a2;
      r.model = served.length() ? served : (String(rd["model"] | "").length() ? String(rd["model"] | "") : model);
      r.ok = true;
      done = true;
      break;
    }
    if (done) break;
    if (why.startsWith("HTTP 422") && why.indexOf("image") >= 0) noVision += model + ",";
    tried += (tried.length() ? " / " : "") + model + ": " + why;
    Serial.println("AI\tNEXT\t" + model + "\t" + why);
    if (why.startsWith("로그인") || why == "서버 주소 오류") break;  // 모델을 바꿔도 소용없는 오류
    // 게이트웨이가 '사진 되는 모델이 전부 한도 초과'라고 하면 다른 모델로 넘어가도 같은 결과 → 한도만 더 깎이니 바로 멈춤
    if (why.startsWith("HTTP 429") && why.indexOf("All vision") >= 0) { tried += " / 전부 한도 초과라 중단"; break; }
  }
  if (!r.ok) r.err = "모든 모델 실패 — " + tried + (note.length() ? " (" + note + ")" : String(""));
  r.ms = millis() - t0;
  return r;
}

}  // namespace ai
