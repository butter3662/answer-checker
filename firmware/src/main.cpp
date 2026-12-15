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

static const int MAX_NETS = 4;
static const char *AP_SSID = "CHECKER-SETUP";
static const char *AP_PASS = "checker1234";
static const char *HOSTNAME = "checker";

WebServer server(80);
DNSServer dns;
WiFiMulti wifiMulti;
Preferences prefs;

// LED는 상태가 바뀔 때만 실제로 씀 (Waveshare는 I2C로 켜고 끄기 때문)
int ledState = -1;
void led(bool on) {
  if ((int)on == ledState) return;
  ledState = on;
  ledSet(on);
}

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
    case OV5640_PID: camName = "OV5640"; s->set_vflip(s, 1); s->set_hmirror(s, 1); break;  // 이 보드에서는 상하·좌우가 뒤집혀 나옴
    default: camName = "PID 0x" + String(s->id.PID, HEX); break;
  }
  s->set_framesize(s, FRAMESIZE_UXGA);
  if (s->set_sharpness) s->set_sharpness(s, 3);  // 글씨 윤곽을 또렷하게
  if (s->set_denoise) s->set_denoise(s, 1);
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
    return "업데이트 실패: " + httpUpdate.getLastErrorString();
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
    int raw = exio::adcRaw();
    float v = batteryVolts(raw);
    h += "<br>배터리: " + (raw < 0 ? String("읽기 실패") : String(v, 2) + " V (원시값 " + String(raw) + ")");
    h += " <small>추정값 — 보정 전</small>";
    int chg = chargingState();
    h += "<br>충전 신호(CHG_DET): " + (chg < 0 ? String("읽기 실패") : String(chg));
    h += "<br>PWR 버튼 신호: " + String(pwrKeyLevel()) + " <small>(눌렀을 때 바뀌는지 확인용)</small>";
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
  h += "<br>남은 PSRAM: " + String(ESP.getFreePsram() / 1024) + " KB";
  h += "<br>" + powerInfoHtml() + "</div>";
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
         "<button style='background:#555' onclick=\"fetch('/diag').then(r=>r.text()).then(t=>{document.getElementById('cs').textContent=t})\">진단</button>";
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
  sensor_t *s = esp_camera_sensor_get();
  if (server.hasArg("size")) {
    framesize_t fs = parseSize(server.arg("size"));
    if (fs != FRAMESIZE_INVALID && fs != s->status.framesize) {
      s->set_framesize(s, fs);
      delay(200);
    }
  }
  // 이전 프레임을 한 장 버림
  camera_fb_t *fb = esp_camera_fb_get();
  if (fb) esp_camera_fb_return(fb);
  fb = esp_camera_fb_get();
  for (int i = 0; i < 2 && !fb; i++) {  // 큰 해상도에서 가끔 실패 → 다시 시도
    Serial.println("CAP\tRETRY");
    delay(100);
    fb = esp_camera_fb_get();
  }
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
  led(true);
  if (MDNS.begin(HOSTNAME)) MDNS.addService("http", "tcp", 80);
  server.on("/", HTTP_GET, handleRootOnline);
  server.on("/capture", HTTP_GET, handleCapture);
  server.on("/diag", HTTP_GET, [] {
    sensor_t *s = camOk ? esp_camera_sensor_get() : nullptr;
    String t = "카메라 " + (camOk ? camName : String("없음")) + " / 크기 설정 " + String(s ? (int)s->status.framesize : -1) +
               " / PSRAM " + String(ESP.getPsramSize() / 1024) + "KB(남음 " + String(ESP.getFreePsram() / 1024) + "KB)" +
               " / 마지막 촬영: " + lastCap;
    server.send(200, "text/plain; charset=utf-8", t);
  });
  server.on("/ota/check", HTTP_GET, [] { server.send(200, "text/plain; charset=utf-8", otaCheck(false)); });
  server.on("/ota/run", HTTP_POST, [] { server.send(200, "text/plain; charset=utf-8", otaCheck(true)); });
  server.on("/wifi/reset", HTTP_POST, handleWifiReset);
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

bool connectSaved(unsigned long timeoutMs) {
  int n = netCount();
  if (n == 0) return false;
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  for (int i = 0; i < n; i++) {
    String s, p; loadNet(i, s, p);
    wifiMulti.addAP(s.c_str(), p.c_str());
  }
  unsigned long t0 = millis();
  while (millis() - t0 < timeoutMs) {
    led((millis() / 150) % 2);
    if (wifiMulti.run(15000) == WL_CONNECTED) return true;
  }
  return false;
}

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
// BOOT 버튼 길게 누르기
// ======================================================================
void pollBootButton() {
  static unsigned long downAt = 0;
  bool down = digitalRead(PIN_BOOT) == LOW;
  if (down && downAt == 0) downAt = millis();
  if (!down && downAt) {
    unsigned long held = millis() - downAt;
    downAt = 0;
    if (held >= 8000) {
      Serial.println("BTN\tRESETWIFI");
      clearNets();
      ESP.restart();
    } else if (held >= 3000 && mode == MODE_ONLINE) {
      Serial.println("BTN\tUPDATE");
      Serial.println("OTA\tRESULT\t" + otaCheck(true));
    }
  }
  // 누르고 있는 동안 LED로 단계 표시: 3초 지나면 빠른 깜빡임, 8초 지나면 꺼짐
  if (down && downAt) {
    unsigned long held = millis() - downAt;
    if (held >= 8000) led(false);
    else if (held >= 3000) led((millis() / 80) % 2);
  }
}

// ======================================================================
void setup() {
  boardEarlyInit();
  led(false);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  Serial.begin(115200);
  delay(300);
  Serial.printf("BOOT\t%s\n", FW_VERSION);

  initCamera();

  mode = MODE_CONNECTING;
  if (connectSaved(40000)) startOnline();
  else startPortal();
}

void loop() {
  pollSerial();
  pollBootButton();
  if (mode == MODE_PORTAL) {
    dns.processNextRequest();
    led((millis() / 700) % 2);
    if (portalRebootAt && (long)(millis() - portalRebootAt) > 0) ESP.restart();
  } else if (mode == MODE_ONLINE) {
    if (WiFi.status() != WL_CONNECTED) {
      // 끊기면 재접속 시도, 1분 넘게 안 되면 재시작해서 설정 모드로
      static unsigned long lostAt = 0;
      if (!lostAt) lostAt = millis();
      if (millis() - lostAt > 5000) wifiMulti.run(15000);
      if (WiFi.status() == WL_CONNECTED) lostAt = 0;
      else if (millis() - lostAt > 60000) ESP.restart();
    }
  }
  server.handleClient();
  delay(2);
}
