// 답 확인 기기 — 1단계: 카메라 테스트 + Wi-Fi 설정 + 인터넷 업데이트(OTA)
//
// 동작 요약
//  - 저장된 Wi-Fi(최대 4개)에 접속 → http://checker.local 또는 IP로 카메라 테스트 페이지
//  - 접속할 Wi-Fi가 없으면 설정용 Wi-Fi "CHECKER-SETUP"(비밀번호 checker1234)을 켬 → 192.168.4.1
//  - USB 시리얼 명령: WIFI\t<ssid>\t<pass> / STATUS / RESETWIFI / UPDATE
//  - BOOT 버튼: 3초 이상 누르면 업데이트 확인·설치, 8초 이상 누르면 Wi-Fi 초기화
//  - 상태 LED: 천천히 깜빡임=설정 모드, 빠르게 깜빡임=접속 중, 켜짐=접속됨

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFiClientSecure.h>
#include "esp_camera.h"
#include "root_cas.h"


#ifndef FW_VERSION
#define FW_VERSION "0.0.0"
#endif
#ifndef OTA_URL
#define OTA_URL ""
#endif

#include "board.h"
#include "cam.h"
#include "battery.h"
#include "ledui.h"
#include "battlog.h"
#include "oled.h"
#include "ai.h"
#include "cloud.h"

static const int MAX_NETS = 4;
static const char *AP_SSID = "CHECKER-SETUP";
static const char *AP_PASS = "checker1234";
static const char *HOSTNAME = "checker";

WebServer server(80);
DNSServer dns;
WiFiMulti wifiMulti;
Preferences prefs;

// 뒤에서 정의하는 것들 (앞쪽 코드에서 먼저 씀)
ai::Result lastRes;
bool hasRes = false;
void runSolve(int num);
void handleSettings();
void handleSettingsSave();
void handleLogin();
void handleSolve();
void handleSolveStatus();
volatile int pendingSolve = 0;  // 웹에서 접수된 문제 번호 (loop에서 처리)
uint32_t solveSeq = 0;          // 풀이가 끝날 때마다 1씩 증가
void redirectTo(const char *where);
String resultText(const ai::Result &r);
void showIdle();

// LED는 ledui(깜빡임 작업)가 맡음. led()는 고정 켜짐/꺼짐용
void led(bool on) { ledui::solid(on); }

enum Mode { MODE_CONNECTING, MODE_ONLINE, MODE_PORTAL };
Mode mode = MODE_CONNECTING;

bool camOk = false;
String camName = "없음";
esp_err_t camErr = ESP_OK;
unsigned long portalRebootAt = 0;  // 설정 모드에서 저장 후 재시작 예약 시각
String serialBuf;

// ======================================================================
// 저장된 Wi-Fi 목록 (NVS)
// ======================================================================
int netCount() {
  prefs.begin("wifi", true);
  int n = prefs.getInt("n", 0);
  prefs.end();
  return n;
}

void loadNet(int i, String &ssid, String &pass) {
  prefs.begin("wifi", true);
  ssid = prefs.getString(("s" + String(i)).c_str(), "");
  pass = prefs.getString(("p" + String(i)).c_str(), "");
  prefs.end();
}

// 같은 SSID가 있으면 비밀번호만 바꾸고, 없으면 맨 앞에 추가(오래된 것부터 밀려남)
void saveNet(const String &ssid, const String &pass) {
  String ss[MAX_NETS], ps[MAX_NETS];
  int n = netCount();
  for (int i = 0; i < n; i++) loadNet(i, ss[i], ps[i]);
  String ns[MAX_NETS], np[MAX_NETS];
  int m = 0;
  ns[m] = ssid; np[m] = pass; m++;
  for (int i = 0; i < n && m < MAX_NETS; i++) {
    if (ss[i] == ssid) continue;
    ns[m] = ss[i]; np[m] = ps[i]; m++;
  }
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.putInt("n", m);
  for (int i = 0; i < m; i++) {
    prefs.putString(("s" + String(i)).c_str(), ns[i]);
    prefs.putString(("p" + String(i)).c_str(), np[i]);
  }
  prefs.end();
}

// 하나 지우기
void deleteNet(const String &ssid) {
  String ss[MAX_NETS], ps[MAX_NETS];
  int n = netCount(), m = 0;
  for (int i = 0; i < n; i++) { String s, p; loadNet(i, s, p); if (s == ssid) continue; ss[m] = s; ps[m] = p; m++; }
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.putInt("n", m);
  for (int i = 0; i < m; i++) { prefs.putString(("s" + String(i)).c_str(), ss[i]); prefs.putString(("p" + String(i)).c_str(), ps[i]); }
  prefs.end();
}
// 저장된 Wi-Fi 이름들 (비밀번호 제외)
String netNames() {
  String o;
  for (int i = 0; i < netCount(); i++) { String s, p; loadNet(i, s, p); if (o.length()) o += ", "; o += s; }
  return o;
}

void clearNets() {
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.end();
}

// ======================================================================
// 카메라
// ======================================================================
void initCamera() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = CAM_PIN_D0; c.pin_d1 = CAM_PIN_D1; c.pin_d2 = CAM_PIN_D2; c.pin_d3 = CAM_PIN_D3;
  c.pin_d4 = CAM_PIN_D4; c.pin_d5 = CAM_PIN_D5; c.pin_d6 = CAM_PIN_D6; c.pin_d7 = CAM_PIN_D7;
  c.pin_xclk = CAM_PIN_XCLK; c.pin_pclk = CAM_PIN_PCLK;
  c.pin_vsync = CAM_PIN_VSYNC; c.pin_href = CAM_PIN_HREF;
  boardCameraBus(c);
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = FRAMESIZE_QSXGA;  // 최대 크기(2592x1944)로 버퍼를 잡고, 실제 크기는 나중에 바꿈
  c.jpeg_quality = 8;  // 숫자가 작을수록 화질이 좋음
  c.fb_count = 1;
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

  camErr = esp_camera_init(&c);
  if (camErr != ESP_OK) {
    esp_camera_deinit();
    c.frame_size = FRAMESIZE_UXGA;
    camErr = esp_camera_init(&c);
  }
  if (camErr != ESP_OK) {
    camOk = false;
    Serial.printf("CAM\tFAIL\t0x%x\n", camErr);
    return;
  }
  sensor_t *s = esp_camera_sensor_get();
  switch (s->id.PID) {
    case OV2640_PID: camName = "OV2640"; break;
    case OV3660_PID: camName = "OV3660"; s->set_vflip(s, 1); break;
    case OV5640_PID: camName = "OV5640"; s->set_vflip(s, 1); break;  // 센서 원본이 거울상으로 나와서 한 번 뒤집음
    default: camName = "PID 0x" + String(s->id.PID, HEX); break;
  }
  s->set_framesize(s, FRAMESIZE_QXGA);  // 풀이용 크기(2048x1536)를 기본으로 둬서 크기 전환을 줄임
  if (s->set_sharpness) s->set_sharpness(s, 3);  // 글씨 윤곽을 또렷하게
  if (s->set_denoise) s->set_denoise(s, 1);
  // 어두운 곳: 자동 노출·자동 이득을 켜고 이득 한계를 올려서 덜 어둡게 (대신 노이즈는 늘어남)
  if (s->set_exposure_ctrl) s->set_exposure_ctrl(s, 1);
  if (s->set_aec2) s->set_aec2(s, 1);
  if (s->set_gain_ctrl) s->set_gain_ctrl(s, 1);
  if (s->set_gainceiling) s->set_gainceiling(s, GAINCEILING_64X);
  camOk = true;
  Serial.printf("CAM\tOK\t%s\n", camName.c_str());
}

framesize_t parseSize(const String &v) {
  if (v == "qvga") return FRAMESIZE_QVGA;
  if (v == "vga")  return FRAMESIZE_VGA;
  if (v == "svga") return FRAMESIZE_SVGA;
  if (v == "xga")  return FRAMESIZE_XGA;
  if (v == "sxga") return FRAMESIZE_SXGA;
  if (v == "uxga") return FRAMESIZE_UXGA;
  if (v == "qxga") return FRAMESIZE_QXGA;
  if (v == "qsxga") return FRAMESIZE_QSXGA;
  return FRAMESIZE_INVALID;
}

// ======================================================================
// 인터넷 업데이트 (GitHub Pages의 latest.json → 새 펌웨어 내려받기)
// ======================================================================
// "a.b.c" 비교: a가 b보다 새것이면 양수
int cmpVersion(const String &a, const String &b) {
  int ai[3] = {0, 0, 0}, bi[3] = {0, 0, 0};
  sscanf(a.c_str(), "%d.%d.%d", &ai[0], &ai[1], &ai[2]);
  sscanf(b.c_str(), "%d.%d.%d", &bi[0], &bi[1], &bi[2]);
  for (int i = 0; i < 3; i++) if (ai[i] != bi[i]) return ai[i] - bi[i];
  return 0;
}

// 아주 단순한 JSON 문자열 값 꺼내기 ("key":"value")
String jsonStr(const String &js, const char *key) {
  String k = String("\"") + key + "\"";
  int i = js.indexOf(k);
  if (i < 0) return "";
  i = js.indexOf(':', i + k.length());
  if (i < 0) return "";
  i = js.indexOf('"', i);
  if (i < 0) return "";
  int j = js.indexOf('"', i + 1);
  if (j < 0) return "";
  return js.substring(i + 1, j);
}

// 반환: 사람이 읽을 결과 문장. apply=true면 새 버전이 있을 때 설치까지 함(성공 시 재부팅).
String otaCheck(bool apply, String *latestOut = nullptr) {
  if (WiFi.status() != WL_CONNECTED) return "인터넷에 연결돼 있지 않아요.";
  WiFiClientSecure client;
  client.setCACert(ROOT_CAS);
  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(client, OTA_URL)) return "업데이트 주소를 열 수 없어요.";
  int code = http.GET();
  if (code != 200) { http.end(); return "업데이트 정보를 못 받았어요 (HTTP " + String(code) + ")."; }
  String body = http.getString();
  http.end();

  String latest = jsonStr(body, "version");
  String url = jsonStr(body, "url");
  if (latestOut) *latestOut = latest;
  if (latest.isEmpty() || url.isEmpty()) return "업데이트 정보 형식이 이상해요.";
  if (cmpVersion(latest, FW_VERSION) <= 0) return "이미 최신 버전이에요 (" FW_VERSION ").";
  if (!apply) return "새 버전 " + latest + "이 있어요.";

  Serial.printf("OTA\tSTART\t%s\n", latest.c_str());
  led(true);
  WiFiClientSecure fwClient;
  fwClient.setCACert(ROOT_CAS);
  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(true);
  t_httpUpdate_return r = httpUpdate.update(fwClient, url);
  // 성공하면 여기 오기 전에 재부팅됨
  if (r == HTTP_UPDATE_FAILED)
    { ledui::off(); return "업데이트 실패: " + httpUpdate.getLastErrorString(); }
  ledui::off();
  return "업데이트할 것이 없어요.";
}

// ======================================================================
// 웹 페이지
// ======================================================================
static const char PAGE_HEAD[] PROGMEM = R"HTML(<!doctype html><html lang="ko"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>XIAO</title>
<style>body{font-family:system-ui,sans-serif;max-width:560px;margin:0 auto;padding:16px;background:#111;color:#eee}
h1{font-size:20px}button,select,input{font-size:16px;padding:10px 14px;border-radius:8px;border:1px solid #444;background:#222;color:#eee;margin:4px 0}
button{background:#2b6cb0;border:0}img{width:100%;border-radius:8px;margin-top:8px;background:#000}
.box{background:#1b1b1b;border-radius:10px;padding:12px;margin:10px 0}.ok{color:#68d391}.bad{color:#fc8181}small{color:#999}
label{display:block;margin-top:8px}input{width:100%;box-sizing:border-box}</style></head><body>)HTML";

String esc(const String &s) {
  String o;
  for (char ch : s) {
    if (ch == '<') o += "&lt;"; else if (ch == '>') o += "&gt;";
    else if (ch == '&') o += "&amp;"; else if (ch == '"') o += "&quot;";
    else o += ch;
  }
  return o;
}

String powerInfoHtml() {
  String h = "보드: " BOARD_NAME;
  if (hasBattery()) {
    batt::update(true);
    int p = batt::percent();
    h += "<br>배터리: ";
    if (p < 0) h += "읽기 실패";
    else {
      h += "<b>" + String(p) + "%</b> (" + String(batt::volts, 2) + " V)";
      if (batt::full()) h += " <span class='ok'>완충</span>";
      else if (batt::charging()) h += " <span class='ok'>충전 중</span> <small>— 추정값이에요. 정확한 값은 충전기를 뺀 뒤에 보여요</small>";
      else if (p <= 5) h += " <span class='bad'>충전 필요</span>";
    }
    h += "<br><small>충전 보정값 " + String(batt::rise, 2) + "V (충전기를 꽂거나 뺄 때마다 새로 잼) · <a href='/batlog' style='color:#63b3ed'>배터리 기록 보기</a></small>";
    h += "<br><small>1100mAh 기준, 100mAh 남으면 0% · 원시값 " + String(exio::adcRaw()) + " · CHG 1이 나온 횟수 " + String(chgOnes()) + "/20</small>";
  }
  return h;
}

void handleRootOnline() {
  String h = FPSTR(PAGE_HEAD);
  h += "<h1>XIAO 카메라 테스트</h1><div class='box'>";
  h += "펌웨어 <b>" FW_VERSION "</b><br>카메라: ";
  h += camOk ? "<span class='ok'>정상 (" + camName + ")</span>"
             : "<span class='bad'>인식 실패 (오류 0x" + String(camErr, HEX) + ")</span>";
  h += "<br>Wi-Fi: " + esc(WiFi.SSID()) + " / " + WiFi.localIP().toString();
  {
    IPAddress g = WiFi.globalIPv6();
    if (g != IPAddress(IPv6)) h += "<br><small>IPv6: [" + g.toString() + "]</small>";
  }
  h += "<br>남은 PSRAM: " + String(ESP.getFreePsram() / 1024) + " KB";
  h += "<br>" + powerInfoHtml() + "</div>";
  h += "<div class='box'><b>정답 확인</b> — 문제지를 25~30cm 위에서 비추고 번호를 넣어요<br>";
  h += ai::loggedIn() ? String("") : String("<span class='bad'>먼저 <a href='/settings' style='color:#63b3ed'>설정</a>에서 로그인하세요</span><br>");
  h += "<input id='qn' type='number' min='1' max='99' placeholder='문제 번호' style='width:45%'> "
       "<button onclick='solveStart()'>풀기</button>"
       "<script>let sseq=" + String(solveSeq) + ";"
       "function solveStart(){const o=document.getElementById('sr');"
       "fetch('/solve',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'n='+document.getElementById('qn').value})"
       ".then(r=>r.text().then(t=>{if(!r.ok){o.textContent=t;return}o.textContent='풀이 중… (10~60초)';const t0=Date.now();"
       "const poll=()=>{if(Date.now()-t0>330000){o.textContent='결과를 못 받았어요. 새로고침해 보세요.';return}"
       "fetch('/solve/status').then(r=>r.json()).then(j=>{if(j.seq>sseq){sseq=j.seq;o.textContent=j.text}else setTimeout(poll,2000)})"
       ".catch(()=>setTimeout(poll,2000))};setTimeout(poll,3000)}))"
       ".catch(e=>{o.textContent='연결 오류: '+e.message})}</script>"
       "<p id='sr' style='font-size:20px'>" + (hasRes ? esc(resultText(lastRes)) : String("")) + "</p>"
       "<a href='/solve/raw' style='color:#63b3ed'>AI 풀이 보기</a> · <a href='/settings' style='color:#63b3ed'>설정 (로그인·서버)</a></div>";
  if (camOk) {
    h += "<div class='box'><select id='sz'><option value='vga'>640×480</option><option value='svga'>800×600</option>"
         "<option value='xga'>1024×768</option><option value='sxga'>1280×1024</option><option value='uxga'>1600×1200</option><option value='qxga' selected>2048×1536</option><option value='qsxga'>2592×1944 (최대)</option></select> "
         "<button onclick='shot()'>사진 찍기</button><br><small>문제지에서 25~30cm 띄워서 찍으면 가장 잘 읽혀요.</small>"
         "<p id='cs'></p><img id='im' alt=''></div>"
         "<script>async function shot(){const cs=document.getElementById('cs');cs.textContent='찍는 중…';const t=Date.now();"
         "try{const r=await fetch('/capture?size='+document.getElementById('sz').value+'&t='+t);"
         "if(!r.ok){cs.textContent='오류: '+await r.text();return;}"
         "const b=await r.blob();document.getElementById('im').src=URL.createObjectURL(b);"
         "cs.textContent='받음: '+Math.round(b.size/1024)+'KB, '+(Date.now()-t)+'ms';}"
         "catch(e){cs.textContent='연결 오류: '+e.message+' — 아래 [진단]을 눌러 보세요';}}</script>"
         "<button style='background:#555' onclick=\"fetch('/diag').then(r=>r.text()).then(t=>{document.getElementById('cs').textContent=t})\">진단</button> "
         "<button style='background:#555' onclick=\"fetch('/cam/reset',{method:'POST'}).then(r=>r.text()).then(t=>{document.getElementById('cs').textContent=t})\">카메라 리셋</button>";
  }
  h += "<div class='box'><button onclick=\"fetch('/ota/check').then(r=>r.text()).then(t=>{document.getElementById('o').textContent=t})\">업데이트 확인</button> "
       "<button onclick=\"if(confirm('새 버전이 있으면 설치하고 재시작할까요?')){document.getElementById('o').textContent='설치 중… 1~2분 뒤 새로고침하세요';fetch('/ota/run',{method:'POST'}).then(r=>r.text()).then(t=>{document.getElementById('o').textContent=t})}\">업데이트 설치</button>"
       "<p id='o'></p></div>";
  h += "<div class='box'><button style='background:#9b2c2c' onclick=\"if(confirm('저장된 Wi-Fi를 모두 지우고 설정 모드로 재시작할까요?'))fetch('/wifi/reset',{method:'POST'})\">Wi-Fi 초기화</button>";
  if (hasBattery()) h += " <button style='background:#555' onclick=\"if(confirm('전원을 끌까요? (USB가 꽂혀 있으면 꺼지지 않아요)'))fetch('/power/off',{method:'POST'})\">전원 끄기</button>";
  h += "</div>";
  h += "</body></html>";
  server.send(200, "text/html; charset=utf-8", h);
}

String lastCap = "아직 없음";

// 직접 HTTP 응답을 써서 보냄 (실패하면 이유를 글자로 돌려줌)
void handleCapture() {
  unsigned long t0 = millis();
  if (!camOk) { lastCap = "카메라 없음"; server.send(503, "text/plain; charset=utf-8", lastCap); return; }
  framesize_t fs = server.hasArg("size") ? parseSize(server.arg("size")) : FRAMESIZE_INVALID;
  camera_fb_t *fb = cam::grab(fs);  // 보라색 먹통이면 카메라를 다시 초기화하고 한 번 더 찍음
  unsigned long t1 = millis();
  if (!fb) {
    lastCap = "촬영 실패: 카메라에서 프레임을 못 받음 (" + String(t1 - t0) + "ms)";
    Serial.println("CAP\tFAIL\tnofb\t" + String(t1 - t0));
    server.send(500, "text/plain; charset=utf-8", lastCap);
    return;
  }
  bool jpegOk = fb->len > 2 && fb->buf[0] == 0xFF && fb->buf[1] == 0xD8;
  Serial.printf("CAP\t%s\t%u bytes\t%ux%u\t%lums\n", jpegOk ? "OK" : "BADJPEG", fb->len, fb->width, fb->height, t1 - t0);
  if (!jpegOk) {
    lastCap = "촬영 실패: 사진 데이터가 깨짐 (" + String(fb->len) + " bytes)";
    esp_camera_fb_return(fb);
    server.send(500, "text/plain; charset=utf-8", lastCap);
    return;
  }
  WiFiClient c = server.client();
  c.printf("HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", fb->len);
  size_t sent = 0;
  while (sent < fb->len) {
    size_t n = c.write(fb->buf + sent, min((size_t)4096, fb->len - sent));
    if (n == 0) break;
    sent += n;
  }
  lastCap = String(sent == fb->len ? "성공" : "전송 끊김") + ": " + String(fb->width) + "x" + String(fb->height) + ", " +
            String(fb->len / 1024) + "KB, 촬영 " + String(t1 - t0) + "ms, 전송 " + String(millis() - t1) + "ms";
  Serial.println("CAP\tSENT\t" + String(sent) + "/" + String(fb->len));
  esp_camera_fb_return(fb);
  c.stop();
}

// ---------- 설정 모드 페이지 ----------
String scanOptions;

void handleRootPortal() {
  String h = FPSTR(PAGE_HEAD);
  h += "<h1>XIAO Wi-Fi 설정</h1><div class='box'><form method='POST' action='/save'>"
       "<label>Wi-Fi 이름(SSID)</label><input name='s' list='nets' autocomplete='off' required>"
       "<datalist id='nets'>" + scanOptions + "</datalist>"
       "<label>비밀번호</label><input name='p' type='password'>"
       "<button type='submit' style='margin-top:12px'>저장하고 재시작</button></form>"
       "<small>최대 " + String(MAX_NETS) + "개까지 기억해요. 폰 핫스팟이면, 저장한 뒤 이 Wi-Fi에서 나와 핫스팟을 다시 켜 주세요.</small></div>";
  int n = netCount();
  if (n) {
    h += "<div class='box'>저장된 Wi-Fi:<br>";
    for (int i = 0; i < n; i++) { String s, p; loadNet(i, s, p); h += "· " + esc(s) + "<br>"; }
    h += "</div>";
  }
  h += "<div class='box'><small>펌웨어 " FW_VERSION " · 카메라 " + String(camOk ? "정상 (" + camName + ")" : "인식 실패") + "</small></div></body></html>";
  server.send(200, "text/html; charset=utf-8", h);
}

void handleSave() {
  String s = server.arg("s"), p = server.arg("p");
  s.trim();
  if (s.isEmpty()) { server.send(400, "text/plain; charset=utf-8", "SSID가 비어 있어요"); return; }
  saveNet(s, p);
  String h = FPSTR(PAGE_HEAD);
  h += "<h1>저장했어요</h1><div class='box'><b>" + esc(s) + "</b>을(를) 저장했어요. 3초 뒤 재시작해서 접속을 시도해요.<br><br>"
       "폰을 그 Wi-Fi(또는 핫스팟)에 연결한 뒤 <b>http://checker.local</b> 로 들어가세요.<br>"
       "<small>접속에 실패하면 다시 XIAO-SETUP이 켜져요.</small></div></body></html>";
  server.send(200, "text/html; charset=utf-8", h);
  portalRebootAt = millis() + 3000;
}

void handleWifiReset() {
  server.send(200, "text/plain; charset=utf-8", "초기화했어요. 설정 모드로 재시작해요.");
  clearNets();
  delay(500);
  ESP.restart();
}

// ======================================================================
// 모드 시작
// ======================================================================
void startOnline() {
  mode = MODE_ONLINE;
  ledui::off();
  configTzTime("KST-9", "pool.ntp.org", "time.google.com");  // 배터리 기록에 실제 시각을 남기려고
  if (MDNS.begin(HOSTNAME)) MDNS.addService("http", "tcp", 80);
  server.on("/", HTTP_GET, handleRootOnline);
  server.on("/capture", HTTP_GET, handleCapture);
  server.on("/diag", HTTP_GET, [] {
    sensor_t *s = camOk ? esp_camera_sensor_get() : nullptr;
    String t = "카메라 " + (camOk ? camName : String("없음")) + " / 크기 설정 " + String(s ? (int)s->status.framesize : -1) +
               " / PSRAM " + String(ESP.getPsramSize() / 1024) + "KB(남음 " + String(ESP.getFreePsram() / 1024) + "KB)" +
               " / 마지막 촬영: " + lastCap + " / 색 검사: " + cam::lastCheck + " / 자동 복구 " + String(cam::recoveries) + "회";
    server.send(200, "text/plain; charset=utf-8", t);
  });
  server.on("/cam/reset", HTTP_POST, [] {
    esp_camera_deinit();
    boardCameraReset();
    initCamera();
    cam::recoveries++;
    server.send(200, "text/plain; charset=utf-8", camOk ? "카메라를 껐다 켰어요. 다시 찍어 보세요." : "카메라 다시 켜기 실패");
  });
  server.on("/ota/check", HTTP_GET, [] { server.send(200, "text/plain; charset=utf-8", otaCheck(false)); });
  server.on("/ota/run", HTTP_POST, [] { server.send(200, "text/plain; charset=utf-8", otaCheck(true)); });
  server.on("/wifi/reset", HTTP_POST, handleWifiReset);
  server.on("/settings", HTTP_GET, handleSettings);
  server.on("/settings", HTTP_POST, handleSettingsSave);
  server.on("/wifi/add", HTTP_POST, [] {
    String s = server.arg("s"), p = server.arg("p");
    s.trim();
    if (s.length()) { saveNet(s, p); wifiMulti.addAP(s.c_str(), p.c_str()); }
    redirectTo("/settings");
  });
  server.on("/wifi/del", HTTP_POST, [] { deleteNet(server.arg("s")); redirectTo("/settings"); });
  server.on("/login", HTTP_POST, handleLogin);
  server.on("/logout", HTTP_POST, [] { ai::logout(); redirectTo("/settings"); });
  server.on("/solve", HTTP_POST, handleSolve);
  server.on("/solve/status", HTTP_GET, handleSolveStatus);
  server.on("/batlog", HTTP_GET, [] {
    if (!battlog::ok) { server.send(500, "text/plain; charset=utf-8", "기록 저장소를 못 열었어요"); return; }
    String all;
    for (const char *p : {battlog::OLD, battlog::PATH}) {
      File f = LittleFS.open(p, "r");
      if (!f) continue;
      String s = f.readString();
      f.close();
      if (all.length() && s.startsWith("time,")) s = s.substring(s.indexOf('\n') + 1);  // 머리줄 한 번만
      all += s;
    }
    server.sendHeader("Content-Disposition", "inline; filename=batt.csv");
    server.send(200, "text/plain; charset=utf-8", all);
  });
  server.on("/batlog/clear", HTTP_POST, [] { battlog::clear(); server.send(200, "text/plain; charset=utf-8", "배터리 기록을 지웠어요"); });
  server.on("/solve/raw", HTTP_GET, [] { server.send(200, "text/plain; charset=utf-8", hasRes ? lastRes.raw : String("아직 없음")); });
  server.on("/models/gemini", HTTP_GET, [] {
    String err, o = ai::refreshGeminiOrder(err);
    o.replace(",", "\n");
    if (!o.length()) server.send(500, "text/plain; charset=utf-8", "gemini 목록 실패: " + err);
    else server.send(200, "text/plain; charset=utf-8", o);
  });
  server.on("/models", HTTP_GET, [] {
    String err, l = ai::listModels(err);
    if (!l.length()) server.send(500, "text/plain; charset=utf-8", "목록 실패: " + (err.length() ? err : String("비어 있음")));
    else server.send(200, "text/plain; charset=utf-8", l);
  });
  server.on("/power/off", HTTP_POST, [] {
    server.send(200, "text/plain; charset=utf-8", "전원을 꺼요");
    delay(300);
    boardPowerOff();
  });
  server.onNotFound([] { server.send(404, "text/plain", "not found"); });
  server.begin();
  Serial.printf("IP\t%s\n", WiFi.localIP().toString().c_str());
}

void startPortal() {
  mode = MODE_PORTAL;
  ledui::portal();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP_STA);
  int n = WiFi.scanNetworks();
  scanOptions = "";
  for (int i = 0; i < n; i++) scanOptions += "<option value=\"" + esc(WiFi.SSID(i)) + "\">";
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  delay(100);
  dns.start(53, "*", WiFi.softAPIP());
  server.on("/", HTTP_GET, handleRootPortal);
  server.on("/save", HTTP_POST, handleSave);
  // 폰의 "로그인 필요" 창이 뜨도록 모든 주소를 설정 페이지로 보냄
  server.onNotFound([] {
    server.sendHeader("Location", "http://192.168.4.1/", true);
    server.send(302, "text/plain", "");
  });
  server.begin();
  Serial.printf("PORTAL\t%s\t%s\n", AP_SSID, WiFi.softAPIP().toString().c_str());
}

// 진짜 인터넷이 되는지: Supabase 서버와 TLS 연결(인증서 확인 포함)이 되면 OK.
// 웹 로그인이 필요한 Wi-Fi(학교 등)는 가짜 응답을 줘서 인증서 확인에서 걸러짐
bool internetOk() {
  WiFiClientSecure c;
  c.setCACert(ROOT_CAS);
  c.setTimeout(6);
  String host = ai::cfg.sbUrl;
  host.replace("https://", "");
  int sl = host.indexOf('/');
  if (sl > 0) host = host.substring(0, sl);
  if (!host.length()) host = "github.com";
  bool ok = c.connect(host.c_str(), 443, 6000);
  c.stop();
  return ok;
}

String netNote = "";  // 마지막 연결 결과 (예: 'paichai wi-fi: 인터넷 안 됨')

// 저장된 Wi-Fi 중 보이는 것을 (원하는 것 먼저, 그다음 신호 센 순) 차례로 붙어 보고,
// 인터넷이 되는 곳에 머문다. 인터넷 되는 곳이 없으면 붙기만 되는 곳에라도 머문다(기기 페이지용).
bool connectBest(unsigned long budgetMs, const String &prefer = "") {
  int n = netCount();
  if (n == 0) return false;
  WiFi.mode(WIFI_STA);
  WiFi.enableIPv6(true);  // 아이폰 핫스팟에서 아이패드가 찾아올 수 있게 (192.0.0.2 문제)
  WiFi.setHostname(HOSTNAME);
  unsigned long t0 = millis();
  ledui::connecting();
  String note;
  String fallbackS, fallbackP;
  while (millis() - t0 < budgetMs) {
    int found = WiFi.scanNetworks(false, false);
    struct Cand { String s, p; int rssi; };
    Cand c[MAX_NETS];
    int k = 0;
    for (int i = 0; i < n; i++) {
      String s, p;
      loadNet(i, s, p);
      int best = -999;
      for (int j = 0; j < found; j++) if (WiFi.SSID(j) == s && WiFi.RSSI(j) > best) best = WiFi.RSSI(j);
      if (best > -999) c[k++] = {s, p, s == prefer ? 1000 : best};
    }
    WiFi.scanDelete();
    for (int a = 0; a < k; a++) for (int b = a + 1; b < k; b++) if (c[b].rssi > c[a].rssi) { Cand t = c[a]; c[a] = c[b]; c[b] = t; }
    if (!k) note = "저장된 Wi-Fi가 안 보여요";
    for (int i = 0; i < k && millis() - t0 < budgetMs; i++) {
      WiFi.disconnect();
      delay(100);
      WiFi.begin(c[i].s.c_str(), c[i].p.c_str());
      unsigned long w = millis();
      while (WiFi.status() != WL_CONNECTED && millis() - w < 12000) delay(100);
      if (WiFi.status() != WL_CONNECTED) { note += c[i].s + ": 연결 실패 / "; continue; }
      if (internetOk()) {
        netNote = note + c[i].s + ": 인터넷 OK";
        Serial.println("WIFI\tOK\t" + c[i].s);
        ledui::off();
        return true;
      }
      note += c[i].s + ": 인터넷 안 됨 / ";
      Serial.println("WIFI\tNOINTERNET\t" + c[i].s);
      if (!fallbackS.length()) { fallbackS = c[i].s; fallbackP = c[i].p; }
    }
    if (fallbackS.length()) break;
    delay(1000);
  }
  if (fallbackS.length()) {  // 인터넷은 안 되지만 붙을 수는 있는 곳
    WiFi.disconnect();
    delay(100);
    WiFi.begin(fallbackS.c_str(), fallbackP.c_str());
    unsigned long w = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - w < 12000) delay(100);
    netNote = note + "→ " + fallbackS + "에 붙음(인터넷 없음)";
    ledui::off();
    return WiFi.status() == WL_CONNECTED;
  }
  netNote = note;
  ledui::off();
  return false;
}

bool connectSaved(unsigned long timeoutMs) { return connectBest(timeoutMs); }

// ======================================================================
// 시리얼 명령 (업로드 페이지에서 Wi-Fi를 넣을 때 사용)
// ======================================================================
void handleSerialLine(String line) {
  line.trim();
  if (line.startsWith("WIFI\t")) {
    int t = line.indexOf('\t', 5);
    String s = t < 0 ? line.substring(5) : line.substring(5, t);
    String p = t < 0 ? "" : line.substring(t + 1);
    if (s.isEmpty()) { Serial.println("ERR\tSSID"); return; }
    saveNet(s, p);
    Serial.println("SAVED\t" + s);
    delay(300);
    ESP.restart();
  } else if (line == "STATUS") {
    Serial.printf("STATUS\t%s\t%s\t%s\t%s\n", FW_VERSION,
                  mode == MODE_ONLINE ? WiFi.localIP().toString().c_str() : "-",
                  camOk ? camName.c_str() : "FAIL",
                  mode == MODE_PORTAL ? "PORTAL" : (mode == MODE_ONLINE ? "ONLINE" : "CONNECTING"));
  } else if (line.startsWith("SOLVE ")) {
    runSolve(line.substring(6).toInt());
  } else if (line == "POWER") {
    int raw = exio::adcRaw();
    Serial.printf("POWER\t%d\t%.2f\t%d\t%d\n", raw, batteryVolts(raw), chargingState(), pwrKeyLevel());
  } else if (line == "RESETWIFI") {
    clearNets();
    Serial.println("CLEARED");
    delay(300);
    ESP.restart();
  } else if (line == "UPDATE") {
    Serial.println("OTA\tRESULT\t" + otaCheck(true));
  }
}

void pollSerial() {
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n') { handleSerialLine(serialBuf); serialBuf = ""; }
    else if (ch != '\r' && serialBuf.length() < 200) serialBuf += ch;
  }
}

// ======================================================================
// 정답 모드 (LED로 알려 줌)
//  PWR 1번 = 문제 초기화·번호 입력 대기
//  번호 입력: PWR을 빠르게 N번 = 숫자 N (0.45초 안에 다시 누르면 같은 자리),
//            0.45초 넘게 쉬면 다음 자리, 0.6초 이상 길게 1번 = 숫자 0, 3초 동안 입력 없으면 촬영
//  촬영 중(카메라를 내리면 안 됨) = 4Hz 깜빡 → 풀이 중 = 1초 꺼짐/1초 켜짐 → 정답 표시(ledui.h 참고)
//  BOOT 2~8초 = 정답 다시 보기 / BOOT 8초 이상 = Wi-Fi 초기화 / PWR 3초 = 전원 끄기
// ======================================================================
enum Ui { UI_IDLE, UI_INPUT, UI_BUSY, UI_RESULT };
Ui ui = UI_IDLE;
int pwrIdle = 1;  // PWR 버튼을 누르지 않았을 때의 신호

static const unsigned long CLICK_GAP_MS = 450;   // 이 안에 다시 누르면 같은 자리
static const unsigned long ZERO_PRESS_MS = 600;  // 이 이상 길게 누르면 숫자 0
static const unsigned long START_WAIT_MS = 3000; // 입력이 없으면 촬영 시작
static const unsigned long POWER_OFF_MS = 3000;  // PWR을 이만큼 누르면 전원 끄기

String entry;              // 확정된 자리들 (예: "2", "22")
int pending = 0;           // 지금 자리에서 누른 횟수
unsigned long lastRel = 0; // 마지막으로 PWR을 뗀 시각
unsigned long entryAt = 0; // 번호 입력 대기에 들어간 시각

void showIdle() {
  if (mode == MODE_ONLINE) {
    String b = hasBattery() ? batt::shortText() : String("");
    int p = hasBattery() ? batt::percent() : -1;
    if (p >= 0 && p <= 5 && !batt::charging()) oled::show("배터리 부족 " + b, "충전해 주세요");
    else oled::show("준비 완료  " + b, "PWR: 번호 입력");
  }
  else if (mode == MODE_PORTAL) oled::show("Wi-Fi 설정 필요", "CHECKER-SETUP");
}
void showInput() {
  String cur = entry + (pending ? String(min(pending, 9)) : String("_"));
  oled::show("번호: " + cur, "3초 쉬면 촬영");
}
void showResult(const ai::Result &r) {
  if (r.ok) oled::big(String(r.num) + "번 정답", r.answer);
  else oled::show(String(r.num) + "번 실패", r.err.substring(0, 30));
}
// 정답을 LED로 표시 (처음부터 다시 재생)
void playResultLed(bool intro = true) {
  if (!hasRes) return;
  if (lastRes.ok) ledui::answer(lastRes.answer, intro);
  else ledui::fail();
}

void runSolve(int num) {
  ui = UI_BUSY;
  if (ai::loggedIn()) cloud::setBusy("solving");  // 원격 페이지에 '풀이 중' 표시
  oled::show(String(num) + "번 촬영 중", "카메라 그대로");
  ledui::shooting();
  cloud::photoUploaded = false;
  ai::onCaptured = [] { ledui::computing(); oled::show("풀이 중", "카메라 내려도 돼요"); };  // 사진은 답이 나온 뒤에 올림 (답을 늦추지 않게)

  Serial.printf("SOLVE\tSTART\t%d\n", num);
  lastRes = ai::solve(num);
  ai::onCaptured = nullptr;
  hasRes = true;
  solveSeq++;
  Serial.printf("SOLVE\t%s\t%d\t%s\t%s\t%lums\n", lastRes.ok ? "OK" : "FAIL", num,
                (lastRes.ok ? lastRes.answer : lastRes.err).c_str(), lastRes.model.c_str(), lastRes.ms);
  showResult(lastRes);
  playResultLed();
  ui = UI_RESULT;
  cloud::pendingPublish = true;  // 결과·사진을 원격 페이지에 올림 (loop에서)
}

#if defined(BOARD_WAVESHARE_S3CAM)
volatile uint32_t pwrRelCnt = 0;
extern volatile bool pwrOffFired;
volatile unsigned long pwrDownAt = 0, pwrUpAt = 0;
volatile bool pwrIsDown = false;
void IRAM_ATTR pwrIsr() {
  bool down = gpio_get_level((gpio_num_t)PIN_PWR_KEY) != pwrIdle;
  unsigned long t = (unsigned long)(esp_timer_get_time() / 1000);
  if (down && !pwrIsDown) { pwrDownAt = t; pwrOffFired = false; pwrIsDown = true; }
  else if (!down && pwrIsDown) { pwrUpAt = t; pwrIsDown = false; pwrRelCnt++; }
}
#endif

struct Btn {
  bool down = false;
  unsigned long at = 0;
  bool hinted = false;
  bool offFired = false;
};
Btn bBoot, bPwr;

void enterInput() {
  ui = UI_INPUT;
  entry = "";
  pending = 0;
  entryAt = lastRel = millis();
  ledui::off();
  showInput();
}
void finishDigit() {
  if (pending > 0) { entry += String(min(pending, 9)); pending = 0; }
}

// PWR을 뗐을 때 (누른 시간 held)
void onPwrRelease(unsigned long held) {
  if (mode != MODE_ONLINE) return;
  if (ui == UI_IDLE || ui == UI_RESULT) { enterInput(); return; }  // 첫 누름은 대기 진입만
  if (ui != UI_INPUT) return;
  if (held >= ZERO_PRESS_MS) { finishDigit(); entry += "0"; }       // 길게 1번 = 0
  else pending++;                                                    // 짧게 = 지금 자리 +1
  showInput();
}

// 입력 시간 처리: 자리 넘김, 3초 후 촬영
void pollEntry(unsigned long now) {
  if (ui != UI_INPUT || bPwr.down) return;
  if (pending > 0 && now - lastRel > CLICK_GAP_MS) { finishDigit(); showInput(); }
  if (pending == 0 && entry.length() && now - lastRel > START_WAIT_MS) {
    int n = entry.toInt();
    if (n < 1 || n > 999) {
      oled::show("번호 " + entry, "1~999만 돼요");
      ledui::fail();
      ui = UI_IDLE;
      return;
    }
    runSolve(n);
    return;
  }
  if (!entry.length() && pending == 0 && now - entryAt > 60000) { ui = UI_IDLE; showIdle(); }  // 1분 동안 아무것도 안 하면 대기 해제
}

// PWR 3초: 전원 끄기 (배터리 전원 유지 신호 BAT_EN을 끔). USB가 꽂혀 있으면 USB 전원으로 계속 켜져 있음
// 풀이 중에는 메인 작업이 서버 응답을 기다리느라 멈춰 있어서, 별도 작업(powerTask)이 버튼을 지켜보다 끈다
volatile bool pwrOffFired = false;   // 이번 누름에서 이미 끄기를 했는지 (누를 때마다 초기화)
volatile bool pwrStillOnMsg = false; // USB 때문에 안 꺼졌음 → 메인에서 안내 표시
// USB 전원 때문에 진짜로 꺼질 수 없을 때: '꺼진 것처럼' 깊은 잠 (충전은 하드웨어가 계속함)
// PWR을 누르면 깨어나서 처음부터 켜짐. 배터리 유지(BAT_EN)는 꺼 둬서 USB를 빼면 완전히 꺼짐
void chargeSleep() {
  Serial.println("POWER\tCHARGE_SLEEP");
  if (ledui::mux) ledui::solid(false);
  delay(30);
  ledSet(false);  // 확장칩은 처음 켜질 때 LED가 켜진 상태로 시작해서(0x67), 직접 꺼 둠 — 잠자는 동안에도 그 상태가 유지됨
  boardPowerOff();
  unsigned long t0 = millis();
  while (digitalRead(PIN_PWR_KEY) == 0 && millis() - t0 < 10000) delay(10);  // 버튼에서 손 뗄 때까지
  delay(200);
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_PWR_KEY, 0);  // PWR 누르면(0) 깨어남
  esp_deep_sleep_start();
}

void powerOffNow() {
  Serial.println("BTN\tPOWEROFF");
  {  // 꺼지기 전 알림: 1.5초 동안 3번 깜빡임
    std::vector<ledui::Step> s;
    ledui::blinks(s, 3, 250, 250);
    ledui::play(s, false);
  }
  vTaskDelay(pdMS_TO_TICKS(1550));
  ledui::solid(false);
  boardPowerOff();
  vTaskDelay(pdMS_TO_TICKS(1500));
  // 여기까지 왔으면 USB 전원으로 아직 켜져 있는 것 → 꺼진 것처럼 깊은 잠
  chargeSleep();
}
#if defined(BOARD_WAVESHARE_S3CAM)
void powerTask(void *) {
  for (;;) {
    if (pwrIsDown && !pwrOffFired && (unsigned long)(millis() - pwrDownAt) >= POWER_OFF_MS) {
      pwrOffFired = true;
      powerOffNow();
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
#endif

void pollButtons() {
  unsigned long now = millis();
  // BOOT: 2~8초 = 정답 다시 보기, 8초 이상 = Wi-Fi 초기화 (업데이트는 웹 페이지에서)
  bool bd = digitalRead(PIN_BOOT) == LOW;
  if (bd && !bBoot.down) { bBoot.down = true; bBoot.at = now; bBoot.hinted = false; }
  if (bd && bBoot.down && !bBoot.hinted && now - bBoot.at >= 8000) { bBoot.hinted = true; oled::show("손 떼면", "Wi-Fi 초기화"); ledui::solid(false); }
  if (!bd && bBoot.down) {
    bBoot.down = false;
    unsigned long held = now - bBoot.at;
    if (held >= 8000) { Serial.println("BTN\tRESETWIFI"); oled::show("Wi-Fi 초기화", "재시작해요"); clearNets(); ESP.restart(); }
    else if (held >= 2000 && hasRes && (ui == UI_RESULT || ui == UI_IDLE)) {
      Serial.println("BTN\tREPLAY");
      ui = UI_RESULT;
      showResult(lastRes);
      playResultLed(false);  // 다시 보기: 처음 5번 점멸 없이
    }
  }
#if defined(BOARD_WAVESHARE_S3CAM)
  // PWR — 누름/뗌은 인터럽트가 기록한 시각을 씀
  static uint32_t seenRel = 0;
  bool pd = pwrIsDown;
  if (pd && !bPwr.down) { bPwr.down = true; bPwr.at = pwrDownAt; bPwr.hinted = false; }
  if (pd && bPwr.down && !bPwr.hinted && now - bPwr.at >= 2000) { bPwr.hinted = true; oled::show("전원 끄기", "계속 누르세요"); }
  if (pwrStillOnMsg) { pwrStillOnMsg = false; oled::show("USB 연결 중엔", "안 꺼져요"); }
  while (seenRel != pwrRelCnt) {
    seenRel = pwrRelCnt;
    unsigned long held = pwrUpAt - pwrDownAt;
    bool fired = pwrOffFired;
    bool hinted = bPwr.hinted;
    bPwr.down = false;
    lastRel = pwrUpAt;
    if (!fired && held >= 30 && held < POWER_OFF_MS) {
      if (hinted && ui != UI_INPUT) showIdle();
      onPwrRelease(held);
    }
  }
  if (!pd) bPwr.down = false;
#endif
  pollEntry(now);
}

// ---------- 웹: 설정·로그인·풀이 ----------
void handleSettings() {
  String h = FPSTR(PAGE_HEAD);
  h += "<h1>설정</h1><div class='box'><b>AI 서버 로그인</b><br>";
  if (ai::loggedIn()) {
    h += "<span class='ok'>로그인됨: " + esc(ai::cfg.email) + "</span>"
         "<form method='POST' action='/logout'><button style='background:#555'>로그아웃</button></form>";
  } else {
    h += "<span class='bad'>로그인 안 됨</span><small> — MAGI와 같은 계정. 비밀번호는 기기에 저장하지 않아요.</small>"
         "<form method='POST' action='/login'><label>이메일</label><input name='e' type='email' autocomplete='username'>"
         "<label>비밀번호</label><input name='p' type='password' autocomplete='current-password'>"
         "<button style='margin-top:10px'>로그인</button></form>";
  }
  h += "</div><div class='box'><form method='POST' action='/settings'>"
       "<label>개인 서버 주소</label><input name='gw' value='" + esc(ai::cfg.gw) + "'>"
       "<label>모델</label><input id='md' name='model' list='mdl' value='" + esc(ai::cfg.model) + "'><datalist id='mdl'></datalist>"
       "<small>기본값: <b>gemini:auto</b> — 쓸 수 있는 gemini 모델을 성능순으로 차례로 시도(한도·오류면 다음 모델). "
       "직접 고르려면 모델 이름을 쉼표로 여러 개 써도 돼요(앞에서부터 시도).</small><br>"
       "<button type='button' style='background:#555;margin-top:6px' onclick=\"document.getElementById('md').value='gemini:auto';const o=document.getElementById('ml');o.textContent='불러오는 중…';"
       "fetch('/models/gemini').then(r=>r.text()).then(t=>{o.innerHTML='';t.trim().split('\\n').forEach((x,i)=>{const b=document.createElement('div');"
       "b.textContent=(i+1)+'. '+x;b.style.cssText='padding:6px;border-bottom:1px solid #333';o.appendChild(b)})})\">gemini 성능순 보기</button> "
       "<button type='button' style='background:#555;margin-top:6px' onclick=\"const o=document.getElementById('ml');o.textContent='불러오는 중…';"
       "fetch('/models').then(r=>r.text().then(t=>{if(!r.ok){o.textContent=t;return}const a=t.trim().split('\\n').filter(Boolean);"
       "const dl=document.getElementById('mdl');dl.innerHTML='';a.forEach(x=>{const op=document.createElement('option');op.value=x;dl.appendChild(op)});"
       "o.innerHTML='';a.forEach(x=>{const b=document.createElement('div');b.textContent=x;b.style.cssText='padding:6px;border-bottom:1px solid #333;cursor:pointer';"
       "b.onclick=()=>{document.getElementById('md').value=x};o.appendChild(b)})}))\">모델 목록 불러오기</button>"
       "<div id='ml' style='max-height:260px;overflow:auto;font-size:14px'></div>"
       "<small>목록에서 누르면 칸에 들어가요 → 저장</small><br><button style='margin-top:10px'>저장</button></form></div>";
  h += "<div class='box'><b>저장된 Wi-Fi</b> <small>(최대 " + String(MAX_NETS) + "개, 새로 넣은 것이 맨 앞)</small><br>";
  for (int i = 0; i < netCount(); i++) {
    String s, p;
    loadNet(i, s, p);
    h += "<form method='POST' action='/wifi/del' style='display:flex;gap:8px;align-items:center;margin:4px 0'>"
         "<span style='flex:1'>" + esc(s) + "</span><input type='hidden' name='s' value='" + esc(s) + "'>"
         "<button style='background:#555;padding:6px 12px'>삭제</button></form>";
  }
  h += "<form method='POST' action='/wifi/add'><label>Wi-Fi 이름</label><input name='s'>"
       "<label>비밀번호</label><input name='p' type='password'>"
       "<button style='margin-top:10px'>추가</button></form>"
       "<small>아이폰 핫스팟은 '호환성 최대화'를 켜야 보여요 (2.4GHz).</small></div>"
       "<p><a href='/' style='color:#63b3ed'>← 처음으로</a></p></body></html>";
  server.send(200, "text/html; charset=utf-8", h);
}
void redirectTo(const char *where) {
  server.sendHeader("Location", where, true);
  server.send(303, "text/plain", "");
}
void handleSettingsSave() {
  String gw = server.arg("gw"), md = server.arg("model");
  gw.trim(); md.trim();
  while (gw.endsWith("/")) gw.remove(gw.length() - 1);
  if (gw.startsWith("https://")) ai::cfg.gw = gw;
  if (md.length()) ai::cfg.model = md;
  ai::save();
  redirectTo("/settings");
}
void handleLogin() {
  String err;
  bool ok = ai::login(server.arg("e"), server.arg("p"), err);
  String h = FPSTR(PAGE_HEAD);
  h += ok ? "<h1>로그인 성공</h1><p class='ok'>" + esc(ai::cfg.email) + "</p>"
          : "<h1>로그인 실패</h1><p class='bad'>" + esc(err) + "</p>";
  h += "<p><a href='/settings' style='color:#63b3ed'>설정으로 돌아가기</a></p></body></html>";
  server.send(200, "text/html; charset=utf-8", h);
}
String resultText(const ai::Result &r) {
  if (!r.ok) return String(r.num) + "번 실패: " + r.err;
  return String(r.num) + "번 정답: " + r.answer + "  (" + String(r.ms / 1000.0, 1) + "초" +
         (r.model.length() ? ", " + r.model : String("")) + ")";
}
// 풀이는 오래 걸려서(10~60초) 요청을 붙잡고 있으면 휴대폰 브라우저가 연결을 끊음 →
// 접수만 하고 바로 답한 뒤, loop()에서 풀고, 페이지는 /solve/status 를 2초마다 확인
void handleSolve() {
  int n = server.arg("n").toInt();
  if (n <= 0 || n > 99) { server.send(400, "text/plain; charset=utf-8", "번호는 1~99"); return; }
  if (pendingSolve || ui == UI_BUSY) { server.send(409, "text/plain; charset=utf-8", "이미 풀이 중이에요"); return; }
  pendingSolve = n;
  server.send(202, "text/plain; charset=utf-8", "접수");
}
void handleSolveStatus() {
  bool busy = pendingSolve || ui == UI_BUSY;
  String t = hasRes ? resultText(lastRes) : String("");
  t.replace("\\", "\\\\"); t.replace("\"", "\\\""); t.replace("\n", " "); t.replace("\r", " ");
  server.send(200, "application/json; charset=utf-8",
              "{\"busy\":" + String(busy ? "true" : "false") + ",\"seq\":" + String(solveSeq) + ",\"text\":\"" + t + "\"}");
}

// ======================================================================
// ---------- 원격 조작 (ai-cam 페이지, Supabase 경유) ----------
void cloudPoll() {
  if (mode != MODE_ONLINE || !ai::loggedIn() || ui == UI_BUSY || WiFi.status() != WL_CONNECTED) return;
  unsigned long now = millis();
  if (cloud::pendingPublish) {
    cloud::pendingPublish = false;
    cloud::publishResult(lastRes);
    cloud::finishCmd(lastRes.ok ? "정답 " + lastRes.answer : "실패");
    return;
  }
  if (ui == UI_INPUT) return;  // 번호 입력 중엔 네트워크로 멈추지 않게
  if (!cloud::lastBeat || now - cloud::lastBeat > 30000) {
    cloud::lastBeat = now;
    int p = hasBattery() ? batt::percent() : -1;
    cloud::beat(FW_VERSION, p, batt::volts, batt::charging(), nullptr, netNames(), netNote);
    return;
  }
  if (now - cloud::lastPoll < 3000) return;
  cloud::lastPoll = now;
  String cmd;
  JsonDocument arg;
  if (!cloud::fetchCmd(cmd, arg)) return;
  Serial.println("CLOUD\tCMD\t" + cmd);
  if (cmd == "solve") {
    int n = arg["n"] | 0;
    if (n < 1 || n > 999) { cloud::finishCmd("번호는 1~999"); return; }
    runSolve(n);  // 끝나면 pendingPublish → 다음 loop에서 결과 올리고 명령 완료
  } else if (cmd == "replay") {
    if (hasRes) { ui = UI_RESULT; showResult(lastRes); playResultLed(false); }
    cloud::finishCmd(hasRes ? "다시 보기" : "아직 결과 없음");
  } else if (cmd == "photo") {
    ui = UI_BUSY;
    ledui::shooting();
    size_t len = 0;
    String err;
    unsigned long tc = millis();
    uint8_t *img = ai::captureCopy(len, err);  // 크기를 바꾸면 OV5640이 먹통이 되기 쉬워서 풀이와 같은 크기로
    String capNote = "찍기 " + String((millis() - tc) / 100 / 10.0, 1) + "초" + (cam::recoveries ? " · 카메라 리셋 " + String(cam::recoveries) + "회" : String(""));
    ledui::off();
    ui = UI_IDLE;
    if (!img) { cloud::finishCmd("촬영 실패: " + err); return; }
    if (ai::lastImg) free(ai::lastImg);
    ai::lastImg = img;
    ai::lastImgLen = len;
    bool up = cloud::uploadPhoto();  // 원격 페이지는 이 명령이 끝난 걸 보고 사진을 새로 불러옴
    cloud::finishCmd(up ? "사진 올림 (" + capNote + ", " + cloud::lastPhotoNote + ")" : "사진 올리기 실패");
  } else if (cmd == "wifi_add") {
    String s = arg["ssid"] | "", p = arg["pass"] | "";
    s.trim();
    if (!s.length()) { cloud::finishCmd("Wi-Fi 이름이 비었어요"); return; }
    saveNet(s, p);
    wifiMulti.addAP(s.c_str(), p.c_str());
    cloud::scrubArg();  // 비밀번호는 서버 기록에서 지움
    cloud::finishCmd("저장함: " + s);
    cloud::lastBeat = 0;  // 목록을 바로 다시 올림
  } else if (cmd == "wifi_use") {
    String s = arg["ssid"] | "";
    cloud::finishCmd("전환 시도: " + s + " (인터넷이 안 되면 다른 Wi-Fi로 돌아옴)");
    connectBest(60000, s);
    cloud::lastBeat = 0;
    cloud::lastOkAt = millis();
  } else if (cmd == "wifi_del") {
    String s = arg["ssid"] | "";
    deleteNet(s);
    cloud::finishCmd("지움: " + s);
    cloud::lastBeat = 0;
  } else if (cmd == "batlog") {
    String all;
    const char *paths[] = {"/batt_old.csv", "/batt.csv"};
    for (auto p : paths) {
      File f = LittleFS.open(p, "r");
      if (!f) continue;
      if (f.size() > 40000) f.seek(f.size() - 40000);
      all += f.readString();
      f.close();
    }
    if (all.length() > 60000) all = all.substring(all.length() - 60000);
    all += "\n# rise=" + String(batt::rise, 3) + " chgMa=" + String(batt::chgMa, 0) + " fw=" FW_VERSION;
    cloud::finishCmd(cloud::uploadLog("batt", all) ? "배터리 기록 올림 (" + String(all.length()) + "자)" : "올리기 실패");
  } else if (cmd == "update") {
    cloud::finishCmd("업데이트 시작");
    otaCheck(true);
  } else {
    cloud::finishCmd("모르는 명령");
  }
}

void setup() {
  boardEarlyInit();
#if defined(BOARD_WAVESHARE_S3CAM)
  // USB를 꽂아서 전원이 들어온 경우(PWR을 안 누르고 있음)는 켜지 말고 충전만: 깊은 잠
  // (PWR로 켜면 버튼을 누르고 있는 중이라 0, 업데이트·재시작은 리셋 이유가 달라서 해당 없음)
  if (esp_reset_reason() == ESP_RST_POWERON) {
    delay(30);
    if (digitalRead(PIN_PWR_KEY) == 1) chargeSleep();
  }
#endif
  ledui::begin();
  ledui::hello();
  pinMode(PIN_BOOT, INPUT_PULLUP);
  Serial.begin(115200);
  delay(300);
  Serial.printf("BOOT\t%s\n", FW_VERSION);

#if defined(BOARD_WAVESHARE_S3CAM)
  delay(200);
  pwrIdle = 1;  // 안 눌렀을 때 1 (실측). 부팅 때 누르고 있으면 잘못 기억할 수 있어 고정값 사용
  // 켤 때 누른 PWR을 아직 누르고 있으면 '누름'으로 기록하지 않음 → 그 뗌은 무시됨
  attachInterrupt(digitalPinToInterrupt(PIN_PWR_KEY), pwrIsr, CHANGE);
  xTaskCreatePinnedToCore(powerTask, "power", 3072, nullptr, 3, nullptr, 1);
#endif
  oled::begin();
  oled::show("답 확인기 " FW_VERSION, "시작 중...");
  ai::load();
  batt::begin();
  battlog::begin();
  battlog::mark("boot");
  initCamera();

  mode = MODE_CONNECTING;
  oled::show("Wi-Fi 연결 중", "");
  if (connectSaved(40000)) {
    startOnline();
    // 켤 때마다 새 버전이 있으면 스스로 업데이트 (페이지에 못 들어가도 껐다 켜면 됨)
    oled::show("업데이트 확인 중", "");
    String r = otaCheck(true);
    Serial.println("OTA\tBOOT\t" + r);
  }
  else startPortal();
  showIdle();
}

void loop() {
  pollSerial();
  pollButtons();
  // 4초 '켜져 있음' 깜빡임은 정말 쉬는 중일 때만 (다른 신호와 섞이지 않게)
  ledui::idleOk = (ui == UI_IDLE || ui == UI_RESULT) && mode == MODE_ONLINE && !pendingSolve;
  cloudPoll();
  if (mode == MODE_PORTAL) {
    dns.processNextRequest();
    if (portalRebootAt && (long)(millis() - portalRebootAt) > 0) ESP.restart();
  } else if (mode == MODE_ONLINE) {
    static unsigned long lostAt = 0, lastTry = 0;
    if (WiFi.status() != WL_CONNECTED) {
      // 끊기면 5초 뒤부터 30초마다 저장된 Wi-Fi를 다시 찾음 (인터넷 되는 곳 우선)
      if (!lostAt) lostAt = millis();
      if (millis() - lostAt > 5000 && (!lastTry || millis() - lastTry > 30000)) {
        lastTry = millis();
        connectBest(45000);
        cloud::lastBeat = 0;
      }
    } else {
      lostAt = 0;
      // 붙어 있는데 2분 넘게 서버와 통신이 안 되면(인터넷 없는 Wi-Fi) 다른 Wi-Fi 찾기
      if (ai::loggedIn() && cloud::lastOkAt && millis() - cloud::lastOkAt > 120000 && millis() - lastTry > 120000) {
        lastTry = millis();
        Serial.println("WIFI\tNO_SERVER\t" + WiFi.SSID());
        connectBest(60000);
        cloud::lastOkAt = millis();
        cloud::lastBeat = 0;
      }
    }
  }
  server.handleClient();
  if (hasBattery()) battlog::poll();
  {  // 대기 화면의 배터리 % 를 30초마다 갱신
    static unsigned long lastIdle = 0;
    if (ui == UI_IDLE && mode == MODE_ONLINE && millis() - lastIdle > 30000) { lastIdle = millis(); showIdle(); }
  }
  if (pendingSolve && mode == MODE_ONLINE) {
    int n = pendingSolve;
    pendingSolve = 0;
    ui = UI_BUSY;  // 접수~시작 사이에도 '풀이 중'으로 보이게
    runSolve(n);
  }
  delay(2);
}
