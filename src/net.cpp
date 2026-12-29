#include "net.h"
#include "params.h"
#include "state.h"
#include "version.h"
#include "program.h"
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <Update.h>
#include <esp_random.h>
#include <ESPmDNS.h>

// ============================================================
// WiFi + Web admin (v1.35.0)
//  - Provisioning: AP hotspot "QingJu-Temp-XXXX" (password
//    12345678) + captive DNS -> http://192.168.4.1/ opens the
//    admin page; pick SSID there and save. Credentials live in
//    their own NVS namespace ("net"), params blob untouched.
//  - STA: auto-connect on boot, auto-reconnect; AP closes once
//    STA is up (reopen from 设置页「开始WiFi设置」or when STA
//    has been down for 60 s).
//  - Web admin on port 80 (STA IP or AP IP): live status,
//    curve, basic params, engineering params, WiFi setup,
//    OTA upload. Reads are open on the LAN; every write needs
//    the admin password (default "admin123", changeable in
//    the page) exchanged for a session cookie.
//  - All HTTP work runs in a dedicated task pinned to core 0
//    at low priority; control (100 ms), Modbus, audio and the
//    LVGL loop never wait on it.
// ============================================================

static WebServer server(80);
static DNSServer dns;
static String cfgSsid, cfgPass, adminPass;
static String sessionToken;
static volatile bool apOn = false;
static volatile bool apRequested = false;
static volatile bool apCancelRequested = false;
static volatile bool apAutoSuppress = false; // r17: user cancelled provisioning; do not auto-reopen the AP
static volatile bool otaReboot = false;
static volatile bool restartReq = false;
static uint32_t apOnSince = 0; static bool mdnsUp = false;
static uint32_t staDownSince = 0;
static String apName;
// r17 WiFi master switch: wifiOn = desired state (persisted in
// Params.wifiEnable), netUp = radio+Web actually running. The net
// task reconciles the two, so toggling from the panel is instant
// and never races HTTP handling on another core.
static volatile bool wifiOn = true;
static volatile bool netUp = false;
static bool taskStarted = false;
static bool initCalled = false;

static void loadNetCfg() {
  Preferences p;
  p.begin("net", false);
  cfgSsid = p.getString("ssid", "");
  cfgPass = p.getString("pass", "");
  adminPass = p.getString("admin", "admin123");
  p.end();
  if (adminPass.length() < 4) adminPass = "admin123";
}
static void saveNetCfg() {
  Preferences p;
  p.begin("net", false);
  p.putString("ssid", cfgSsid);
  p.putString("pass", cfgPass);
  p.putString("admin", adminPass);
  p.end();
}

bool netWifiEnabled() { return wifiOn; }
bool netStaConnected() { return netUp && WiFi.status() == WL_CONNECTED; }
bool netApActive() { return netUp && apOn; }
String netApName() { return apName; }
String netIpText() {
  if (!wifiOn || !netUp) return String("--");
  if (netStaConnected()) return WiFi.localIP().toString();
  if (apOn) return WiFi.softAPIP().toString();
  return String("--");
}
String netStatusText() {
  // Device font is a subset: never render an arbitrary (possibly
  // Chinese) SSID on-device -- it would show tofu boxes. The SSID
  // itself is visible in the Web admin.
  if (!wifiOn) return String("已关");
  if (apOn || apRequested) return String("配网中"); // r17: explicit feedback after tapping WiFi配网
  if (netStaConnected()) return String("已连接");
  return String("未连接");
}

static void startAp() {
  if (apOn) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apName.c_str(), "12345678");
  dns.start(53, "*", WiFi.softAPIP());
  apOn = true; apOnSince = millis();
  Serial.printf("net: AP %s up at %s\n", apName.c_str(),
                WiFi.softAPIP().toString().c_str());
}
static void stopAp() {
  if (!apOn) return;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apOn = false;
  Serial.println("net: AP off (STA connected)");
}
void netStartProvisioning() { if (wifiOn) { apAutoSuppress = false; apRequested = true; } }
void netCancelProvisioning() { apCancelRequested = true; }
bool netProvisioning() { return wifiOn && (apOn || apRequested); }

// ---------- auth ----------
static bool authed() {
  if (!sessionToken.length()) return false;
  String c = server.header("Cookie"); // exact cookie value, not substring
  int i = 0;
  while (i < (int)c.length()) {
    int semi = c.indexOf(';', i); if (semi < 0) semi = c.length();
    String part = c.substring(i, semi); part.trim();
    if (part == "session=" + sessionToken) return true;
    i = semi + 1;
  }
  return false;
}
static void needAuth() {
  server.send(401, "application/json", "{\"ok\":false,\"err\":\"auth\"}");
}

// ---------- tiny JSON helpers (no ArduinoJson dependency) ----------
// Locate "key" <ws> : <ws> and return index of the value, or -1.
// Standard JSON emitters (Python json.dumps) put spaces around the
// colon; the old exact "\"key\":" match silently ignored every
// field from such clients while still answering ok.
static int jvalPos(const String& b, const char* key) {
  String pat = String("\"") + key + "\"";
  int i = b.indexOf(pat);
  if (i < 0) return -1;
  i += pat.length();
  while (i < (int)b.length() && isspace((unsigned char)b[i])) i++;
  if (i >= (int)b.length() || b[i] != ':') return -1;
  i++;
  while (i < (int)b.length() && isspace((unsigned char)b[i])) i++;
  return i;
}
static bool jnum(const String& b, const char* key, float& out) {
  int i = jvalPos(b, key);
  if (i < 0) return false;
  String rest = b.substring(i);
  rest.trim();
  // JSON booleans are natural for API/AI callers ({"run":true});
  // toFloat("true") is 0, which used to invert the request.
  if (rest.startsWith("true")) { out = 1; return true; }
  if (rest.startsWith("false")) { out = 0; return true; }
  if (!rest.length() || !(isdigit((unsigned char)rest[0]) || rest[0] == '-' ||
                          rest[0] == '+' || rest[0] == '.'))
    return false; // malformed value: ignore the field, do not apply 0
  out = rest.toFloat();
  return isfinite(out);
}
static bool jstr(const String& b, const char* key, String& out) {
  int i = jvalPos(b, key);
  if (i < 0 || i >= (int)b.length() || b[i] != '"') return false;
  i++;
  out = "";
  for (; i < (int)b.length(); i++) {
    char c = b[i];
    if (c == '"') return true;
    if (c == '\\' && i + 1 < (int)b.length()) {
      char n = b[++i];
      if (n == 'n') out += '\n';
      else if (n == 't') out += '\t';
      else if (n == 'r') out += '\r';
      else if (n == 'u' && i + 4 < (int)b.length()) {
        // \uXXXX (Python ensure_ascii) -> UTF-8, incl. surrogate pairs;
        // Chinese SSID/password via API used to arrive as literal "u5bb6"
        auto hex4 = [&](int at) -> int {
          int v = 0;
          for (int k = 0; k < 4; k++) {
            char h = b[at + k]; v <<= 4;
            v += isdigit((unsigned char)h) ? h - '0' :
                 (h >= 'a' && h <= 'f') ? h - 'a' + 10 :
                 (h >= 'A' && h <= 'F') ? h - 'A' + 10 : 0;
          }
          return v;
        };
        uint32_t cp = hex4(i + 1); i += 4;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < (int)b.length() &&
            b[i + 1] == '\\' && b[i + 2] == 'u') {
          uint32_t lo = hex4(i + 3);
          if (lo >= 0xDC00 && lo <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 6;
          }
        }
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
      }
      else out += n; // \" \\ \/ and anything else verbatim
    } else out += c;
  }
  return false;
}
static String fnum(float v, int dec = 1) {
  if (isnan(v) || isinf(v)) return "null";
  return String(v, dec);
}
static String jsonEsc(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

// ---------- API handlers ----------
static void apiStatus() {
  String j = "{";
  j += "\"version\":\"" FW_VERSION_STR "\",";
  j += "\"pv\":" + fnum(S.sensorFault ? NAN : S.pv) + ",";
  j += "\"sp\":" + fnum(P.setpoint) + ",";
  j += "\"output\":" + fnum(S.output, 0) + ",";
  j += "\"outOn\":" + String(S.outOn ? "true" : "false") + ",";
  j += "\"run\":" + String(P.runEnable ? "true" : "false") + ",";
  j += "\"alarmHi\":" + fnum(P.alarmHi) + ",\"alarmLo\":" + fnum(P.alarmLo) + ",";
  j += "\"fault\":" + String(S.faultCode) + ",";
  j += "\"alarmAny\":" + String(S.alarmAny ? "true" : "false") + ",";
  j += "\"timerSec\":" + String(S.timerSecShown) + ",";
  j += "\"progState\":" + String(S.progState) + ",\"progRecipe\":" + String(S.progRecipe) +
       ",\"progSeg\":" + String(S.progSeg) + ",\"progSp\":" + fnum(programEffectiveSp()) +
       ",\"progSegRemainSec\":" + String(S.progSegRemainSec) +
       ",\"progTotalRemainSec\":" + String(S.progTotalRemainSec) +
       ",\"progSegType\":" + String(S.progSegType) +
       ",\"progWaiting\":" + String(S.progWaiting ? "true" : "false") +
       ",\"progEnabled\":" + String(PG.enabled ? "true" : "false") + ",";
  j += "\"timerEnable\":" + String(P.timerEnable ? "true" : "false") + ",";
  j += "\"coolingMode\":" + String(P.coolingMode ? "true" : "false") + ",";
  j += "\"delta\":" + fnum(S.sensorFault ? NAN : programEffectiveSp() - S.pv) + ",";
  j += "\"heap\":" + String((unsigned)ESP.getFreeHeap()) + ",";
  j += "\"authed\":" + String(authed() ? "true" : "false") + ",";
  j += "\"uptime\":" + String(S.uptimeSec) + ",";
  j += "\"wifi\":{\"enabled\":" + String(wifiOn ? "true" : "false") +
       ",\"connected\":" + String(netStaConnected() ? "true" : "false") +
       ",\"ssid\":\"" + jsonEsc(cfgSsid) + "\",\"ip\":\"" + netIpText() +
       "\",\"rssi\":" + String(netStaConnected() ? WiFi.RSSI() : 0) +
       ",\"ap\":" + String(apOn ? "true" : "false") +
       ",\"apName\":\"" + apName + "\"}}";
  server.send(200, "application/json", j);
}
static void apiHistory() {
  String j = "{\"sp\":" + fnum(programEffectiveSp()) + ",\"pts\":[";
  for (int i = 0; i < 240; i++) {
    float v = S.history[(S.histHead + State::HIST_N - 240 + i) % State::HIST_N]; // last 20 min
    if (i) j += ",";
    j += fnum(v);
  }
  j += "],\"spPts\":[";
  for (int i = 0; i < 240; i++) {
    if (i) j += ",";
    j += fnum(S.spHistory[(S.histHead + State::HIST_N - 240 + i) % State::HIST_N]);
  }
  j += "]}";
  server.send(200, "application/json", j);
}
static void apiParamsGet() {
  String j = "{";
  j += "\"setpoint\":" + fnum(P.setpoint) + ",\"alarmHi\":" + fnum(P.alarmHi) +
       ",\"alarmLo\":" + fnum(P.alarmLo) +
       ",\"run\":" + String(P.runEnable ? "true" : "false") +
       ",\"brightness\":" + String((int)lroundf(P.brightness * 100.0f / 255.0f)) +
       ",\"volume\":" + String(P.volume) +
       ",\"soundOn\":" + String(P.soundOn ? "true" : "false") +
       ",\"alarmBeep\":" + String(P.alarmBeep ? "true" : "false") +
       ",\"sleepMin\":" + String(P.sleepMin) +
       ",\"timerEnable\":" + String(P.timerEnable ? "true" : "false") +
       ",\"timerMin\":" + String(S.timerMinShown) +
       ",\"timer\":\"" + String(S.timerMinShown / 60 < 10 ? "0" : "") + String(S.timerMinShown / 60) +
       ":" + String(S.timerMinShown % 60 < 10 ? "0" : "") + String(S.timerMinShown % 60) + "\"" +
       ",\"timerH\":" + String(S.timerMinShown / 60) +
       ",\"timerM\":" + String(S.timerMinShown % 60) +
       ",\"spMin\":" + fnum(P.spMin) + ",\"spMax\":" + fnum(P.spMax) + "}";
  server.send(200, "application/json", j);
}
static void apiParamsPost() {
  if (!authed()) return needAuth();
  String b = server.arg("plain");
  float v;
  if (jnum(b, "setpoint", v)) P.setpoint = v;
  if (jnum(b, "alarmHi", v)) P.alarmHi = v;
  if (jnum(b, "alarmLo", v)) P.alarmLo = v;
  if (jnum(b, "run", v)) P.runEnable = v != 0;
  if (jnum(b, "brightness", v))
    P.brightness = (uint8_t)constrain((int32_t)lroundf(v * 255.0f / 100.0f), 16, 255);
  if (jnum(b, "volume", v)) P.volume = (uint8_t)constrain((int)v, 0, 100);
  if (jnum(b, "soundOn", v)) P.soundOn = v != 0;
  if (jnum(b, "alarmBeep", v)) P.alarmBeep = v != 0;
  if (jnum(b, "sleepMin", v)) P.sleepMin = (uint16_t)constrain((int)v, 0, 120);
  if (jnum(b, "timerEnable", v)) P.timerEnable = v != 0;
  { // v37 unified HH:MM string wins; timerH/timerM/timerMin kept for compat
    // r7 P0: old code found the key:value colon of "timer" itself and
    // always parsed 00:00 (setting a timer via API cancelled it).
    String ts; bool done = false;
    if (jstr(b, "timer", ts)) {
      int c1 = ts.indexOf(':');
      if (c1 > 0) { int h = ts.substring(0, c1).toInt();
        int m = ts.substring(c1 + 1).toInt();
        if (h >= 0 && h <= 23 && m >= 0 && m <= 59) {
          S.timerSetReq = (int16_t)(h * 60 + m); done = true; } } }
    float th, tm; bool hasH = !done && jnum(b, "timerH", th), hasM = !done && jnum(b, "timerM", tm);
    if (hasH || hasM) { // v36 two-segment 时/分 setting (0时0分 cancels)
      int h = hasH ? constrain((int)th, 0, 23) : 0;
      int m = hasM ? constrain((int)tm, 0, 59) : 0;
      S.timerSetReq = (int16_t)(h * 60 + m);
    } else if (!done && jnum(b, "timerMin", v))
      S.timerSetReq = (int16_t)constrain((int)v, 0, 1439); }
  paramsValidate();
  paramsSave();
  server.send(200, "application/json", "{\"ok\":true}");
}
static void apiEngGet() {
  if (!authed()) return needAuth();
  String j = "{";
  j += "\"kp\":" + fnum(P.kp, 3) + ",\"ki\":" + fnum(P.ki, 4) + ",\"kd\":" + fnum(P.kd, 2) +
       ",\"cycleSec\":" + String(P.cycleSec) + ",\"outMax\":" + fnum(P.outMax, 1) +
       ",\"spMin\":" + fnum(P.spMin) + ",\"spMax\":" + fnum(P.spMax) +
       ",\"sensorOffset\":" + fnum(P.sensorOffset, 2) + ",\"filterK\":" + fnum(P.filterK, 2) +
       ",\"overTempCut\":" + String(P.overTempCut ? "true" : "false") +
       ",\"alarmCoil\":" + String(P.alarmCoil ? "true" : "false") +
       ",\"coolingMode\":" + String(P.coolingMode ? "true" : "false") +
       ",\"outMin\":" + fnum(P.outMin) + ",\"acqScaleDiv\":" + String(P.acqScaleDiv) +
       ",\"slaveId\":" + String(P.slaveId) + ",\"slaveBaud\":" + String(P.slaveBaud) +
       ",\"slaveParity\":" + String(P.slaveParity) +
       ",\"acqId\":" + String(P.acqId) + ",\"acqBaud\":" + String(P.acqBaud) +
       ",\"acqParity\":" + String(P.acqParity) + ",\"acqFunc\":" + String(P.acqFunc) +
       ",\"acqRegAddr\":" + String(P.acqRegAddr) + ",\"acqFormat\":" + String(P.acqFormat) +
       ",\"acqByteOrder\":" + String(P.acqByteOrder) +
       ",\"acqPollMs\":" + String(P.acqPollMs) + ",\"acqTimeoutMs\":" + String(P.acqTimeoutMs) +
       ",\"acqRetries\":" + String(P.acqRetries) +
       ",\"ioId\":" + String(P.ioId) + ",\"ioCoilAddr\":" + String(P.ioCoilAddr) +
       ",\"ioAlarmAddr\":" + String(P.ioAlarmAddr) + ",\"ioFunc\":" + String(P.ioFunc) + "}";
  server.send(200, "application/json", j);
}
static void apiEngPost() {
  if (!authed()) return needAuth();
  String b = server.arg("plain");
  float v;
  if (jnum(b, "kp", v)) P.kp = v;
  if (jnum(b, "ki", v)) P.ki = v;
  if (jnum(b, "kd", v)) P.kd = v;
  if (jnum(b, "cycleSec", v)) P.cycleSec = (uint16_t)constrain((int)v, 2, 60);
  if (jnum(b, "outMax", v)) P.outMax = v;
  if (jnum(b, "spMin", v)) P.spMin = v;
  if (jnum(b, "spMax", v)) P.spMax = v;
  if (jnum(b, "sensorOffset", v)) P.sensorOffset = v;
  if (jnum(b, "filterK", v)) P.filterK = v;
  if (jnum(b, "overTempCut", v)) P.overTempCut = v != 0;
  if (jnum(b, "alarmCoil", v)) P.alarmCoil = v != 0;
  if (jnum(b, "coolingMode", v)) P.coolingMode = v != 0;
  if (jnum(b, "outMin", v)) P.outMin = constrain(v, 0.0f, P.outMax);
  if (jnum(b, "acqScaleDiv", v)) P.acqScaleDiv = (int16_t)constrain((int)v, 1, 1000);
  if (jnum(b, "slaveId", v)) P.slaveId = (uint8_t)constrain((int)v, 1, 247);
  if (jnum(b, "slaveBaud", v)) P.slaveBaud = (uint32_t)v;
  if (jnum(b, "slaveParity", v)) P.slaveParity = (uint8_t)constrain((int)v, 0, 2);
  if (jnum(b, "acqId", v)) P.acqId = (uint8_t)constrain((int)v, 1, 247);
  if (jnum(b, "acqBaud", v)) P.acqBaud = (uint32_t)v;
  if (jnum(b, "acqParity", v)) P.acqParity = (uint8_t)constrain((int)v, 0, 2);
  if (jnum(b, "acqFunc", v)) P.acqFunc = (v == 4 ? 4 : 3);
  if (jnum(b, "acqRegAddr", v)) P.acqRegAddr = (uint16_t)constrain((int)v, 0, 65535);
  if (jnum(b, "acqFormat", v)) {
    uint8_t fmt = (uint8_t)constrain((int)v, 0, 4);
    if (fmt != P.acqFormat) { // unchanged: keep a custom scale divisor set via Modbus
      P.acqFormat = fmt;
      P.acqDataType = fmt == 3 ? 2 : (fmt == 4 ? 1 : 0);
      P.acqScaleDiv = fmt == 1 ? 100 : (fmt == 2 || fmt == 3 ? 1 : 10);
    }
  }
  if (jnum(b, "acqByteOrder", v)) P.acqByteOrder = (uint8_t)constrain((int)v, 0, 3);
  if (jnum(b, "acqPollMs", v)) P.acqPollMs = (uint16_t)constrain((int)v, 100, 5000);
  if (jnum(b, "acqTimeoutMs", v)) P.acqTimeoutMs = (uint16_t)constrain((int)v, 50, 5000);
  if (jnum(b, "acqRetries", v)) P.acqRetries = (uint8_t)constrain((int)v, 0, 5);
  if (jnum(b, "ioId", v)) P.ioId = (uint8_t)constrain((int)v, 1, 247);
  if (jnum(b, "ioCoilAddr", v)) P.ioCoilAddr = (uint16_t)constrain((int)v, 0, 65535);
  if (jnum(b, "ioAlarmAddr", v)) P.ioAlarmAddr = (uint16_t)constrain((int)v, 0, 65535);
  if (jnum(b, "ioFunc", v)) P.ioFunc = (v == 6 || v == 15 ? (uint8_t)v : 5);
  if (jnum(b, "autoTune", v) && v != 0) P.autoTuneReq = true;
  paramsValidate();
  paramsSave();
  server.send(200, "application/json",
              "{\"ok\":true,\"note\":\"baud/parity take effect after reboot\"}");
}

static String progJson() {
  String j = "{";
  j += "\"state\":" + String(S.progState) + ",\"recipe\":" + String(S.progRecipe) +
       ",\"seg\":" + String(S.progSeg) + ",\"progSp\":" + fnum(programEffectiveSp()) +
       ",\"segRemainSec\":" + String(S.progSegRemainSec) +
       ",\"totalRemainSec\":" + String(S.progTotalRemainSec) +
       ",\"segType\":" + String(S.progSegType) +
       ",\"waiting\":" + String(S.progWaiting ? "true" : "false") +
       ",\"enabled\":" + String(PG.enabled ? "true" : "false") +
       ",\"curRecipe\":" + String(PG.curRecipe) +
       ",\"waitEnable\":" + String(PG.waitEnable ? "true" : "false") +
       ",\"waitBand\":" + fnum(PG.waitBand) +
       ",\"resumeEnable\":" + String(PG.resumeEnable ? "true" : "false") +
       ",\"recipes\":[";
  for (int r = 0; r < PROG_RECIPES; r++) {
    if (r) j += ",";
    j += "{\"segCount\":" + String(PG.recipes[r].segCount) + ",\"segs\":[";
    for (int i = 0; i < PROG_SEGS; i++) {
      if (i) j += ",";
      j += "{\"target\":" + fnum(PG.recipes[r].segs[i].target) +
           ",\"durMin\":" + String(PG.recipes[r].segs[i].durMin) + "}";
    }
    j += "]}";
  }
  j += "]}";
  return j;
}
static void apiProgramGet() { server.send(200, "application/json", progJson()); }
// POST /api/program: any subset of
//   {enabled:0/1 (master switch, default off), recipe:0..3,
//    segCount:1..16, waitEnable:0/1, waitBand:degC,
//    resumeEnable:0/1, segs:[{target,durMin}...] (for recipe),
//    cmd:"start|pause|resume|stop|skip"}
// Writes need auth. Segment array is parsed in order; missing
// trailing segments keep their old values.
static void apiProgramPost() {
  if (!authed()) return needAuth();
  String b = server.arg("plain");
  float v;
  int recipe = PG.curRecipe;
  if (jnum(b, "recipe", v)) recipe = constrain((int)v, 0, PROG_RECIPES - 1);
  // r7: running recipe is read-only via API/Web too (device UI already
  // locks it). Identical re-sends (Web save-before-cmd) still pass.
  bool lockRun = programActive() && recipe == S.progRecipe;
  if (programActive() && recipe != S.progRecipe && jnum(b, "recipe", v) &&
      b.indexOf("\"cmd\"") < 0 && b.indexOf("\"segs\"") < 0)
    return server.send(409, "application/json", "{\"ok\":false,\"err\":\"program running\"}");
  PG.curRecipe = (uint8_t)recipe;
  if (jnum(b, "segCount", v) && !lockRun)
    PG.recipes[recipe].segCount = (uint8_t)constrain((int)v, 1, PROG_SEGS);
  if (jnum(b, "waitEnable", v)) PG.waitEnable = v != 0;
  if (jnum(b, "waitBand", v)) PG.waitBand = constrain(v, 0.5f, 50.0f);
  if (jnum(b, "resumeEnable", v)) PG.resumeEnable = v != 0;
  int si = b.indexOf("\"segs\"");
  if (si >= 0 && !lockRun) {
    // parse per segment object: key order inside {..} must not matter
    int pos = si, idx = 0;
    while (idx < PROG_SEGS) {
      int ob = b.indexOf('{', pos); if (ob < 0) break;
      int oe = b.indexOf('}', ob); if (oe < 0) break;
      String obj = b.substring(ob, oe + 1); float t, d;
      if (jnum(obj, "target", t))
        PG.recipes[recipe].segs[idx].target = constrain(t, -300.0f, 2000.0f);
      if (jnum(obj, "durMin", d))
        PG.recipes[recipe].segs[idx].durMin = (uint16_t)constrain((int)d, 0, 1439);
      pos = oe + 1; idx++;
    }
  }
  programValidate();
  programSave();
  if (jnum(b, "enabled", v)) programSetEnabled(v != 0);
  String cmd;
  if (jstr(b, "cmd", cmd)) {
    int8_t c = cmd == "start" ? PROG_CMD_START : cmd == "pause" ? PROG_CMD_PAUSE :
               cmd == "resume" ? PROG_CMD_RESUME : cmd == "stop" ? PROG_CMD_STOP :
               cmd == "skip" ? PROG_CMD_SKIP : PROG_CMD_NONE;
    if (c == PROG_CMD_NONE)
      return server.send(400, "application/json", "{\"ok\":false,\"err\":\"bad cmd\"}");
    programRequest(c, (int8_t)recipe);
  }
  server.send(200, "application/json", progJson());
}
static void apiLogin() {
  // Brute-force brake: 5 failures lock login for 60 s (the default
  // password is documented, so unlimited guessing must not work).
  static int failCnt = 0;
  static uint32_t lockUntil = 0;
  if ((int32_t)(millis() - lockUntil) < 0)
    return server.send(429, "application/json", "{\"ok\":false,\"err\":\"locked\"}");
  String b = server.arg("plain"), pw;
  if (!jstr(b, "password", pw) || pw != adminPass) {
    if (++failCnt >= 5) { failCnt = 0; lockUntil = millis() + 60000; }
    return server.send(401, "application/json", "{\"ok\":false}");
  }
  failCnt = 0;
  char tok[33];
  snprintf(tok, sizeof tok, "%08lx%08lx%08lx%08lx",
           (unsigned long)esp_random(), (unsigned long)esp_random(),
           (unsigned long)esp_random(), (unsigned long)esp_random());
  sessionToken = tok;
  server.sendHeader("Set-Cookie", "session=" + sessionToken + "; Path=/; HttpOnly; SameSite=Lax");
  server.send(200, "application/json", "{\"ok\":true}");
}
static void apiSession() {
  server.send(200, "application/json",
              authed() ? "{\"ok\":true,\"authed\":true}"
                       : "{\"ok\":true,\"authed\":false}");
}
static void apiLogout() {
  if (!authed()) return needAuth(); // LAN peers must not kick the admin out
  sessionToken = "";
  server.sendHeader("Set-Cookie", "session=; Path=/; Max-Age=0; HttpOnly; SameSite=Lax");
  server.send(200, "application/json", "{\"ok\":true}");
}
static void apiPassword() {
  if (!authed()) return needAuth();
  String b = server.arg("plain"), pw;
  if (!jstr(b, "password", pw) || pw.length() < 4 || pw.length() > 32)
    return server.send(400, "application/json", "{\"ok\":false,\"err\":\"length 4..32\"}");
  adminPass = pw;
  saveNetCfg();
  sessionToken = ""; // rotate: old cookie dies with the old password
  server.send(200, "application/json", "{\"ok\":true}");
}
static void apiWifiScan() {
  if (!apOn && !authed()) return needAuth(); // provisioning AP: open; on LAN: no unauthenticated blocking scan
  int n = WiFi.scanNetworks(false, true);
  // sort indices by RSSI desc, drop duplicate/empty SSIDs
  int idx[64]; int m = 0;
  for (int i = 0; i < n && m < 64; i++) if (WiFi.SSID(i).length()) idx[m++] = i; // sort before truncating to 20 shown
  for (int i = 0; i < m; i++) for (int k = i + 1; k < m; k++)
    if (WiFi.RSSI(idx[k]) > WiFi.RSSI(idx[i])) { int tmp = idx[i]; idx[i] = idx[k]; idx[k] = tmp; }
  String j = "{\"nets\":[";
  int shown = 0;
  for (int i = 0; i < m && shown < 20; i++) {
    bool dup = false;
    for (int k = 0; k < i; k++) if (WiFi.SSID(idx[k]) == WiFi.SSID(idx[i])) { dup = true; break; }
    if (dup) continue;
    if (shown++) j += ",";
    j += "{\"ssid\":\"" + jsonEsc(WiFi.SSID(idx[i])) + "\",\"rssi\":" +
         String(WiFi.RSSI(idx[i])) + ",\"open\":" +
         String(WiFi.encryptionType(idx[i]) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
  }
  j += "]}";
  WiFi.scanDelete();
  server.send(200, "application/json", j);
}
static String prevSsid, prevPass;
static uint32_t wifiTrialUntil = 0; // 0 = not trialling new creds
static void apiWifiSave() {
  if (!authed()) return needAuth();
  String b = server.arg("plain"), ssid, pass;
  if (!jstr(b, "ssid", ssid) || !ssid.length() || ssid.length() > 32)
    return server.send(400, "application/json", "{\"ok\":false,\"err\":\"ssid\"}");
  jstr(b, "password", pass);
  if (pass.length() > 63)
    return server.send(400, "application/json", "{\"ok\":false,\"err\":\"password\"}");
  // Trial first, persist on connect; on timeout roll back to the
  // previous working credentials instead of stranding the device.
  prevSsid = cfgSsid; prevPass = cfgPass;
  cfgSsid = ssid; cfgPass = pass;
  wifiTrialUntil = millis() + 30000;
  apRequested = false;
  server.send(200, "application/json", "{\"ok\":true,\"note\":\"connecting\"}");
  WiFi.disconnect(); // r7: force a down->up cycle; otherwise the trial check saw the OLD connection and persisted unverified credentials
  WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
  staDownSince = millis();
}
static bool otaUploadOk = false; // set only by a completed, authed upload
static bool otaHeadChecked = false, otaHeadOk = false;
// OTA progress for the device UI (net task writes, uiTick reads)
volatile uint8_t gOtaState = 0; // 0 idle, 1 uploading, 2 done (rebooting), 3 failed
volatile uint8_t gOtaPct = 0;   // 0..100
volatile uint32_t gOtaBytes = 0, gOtaTotal = 0;
char gOtaName[48] = "";
char gOtaErr[40] = "";
static void otaFail(const char* why) {
  if (gOtaState == 3) return; // keep the first (most specific) reason
  strncpy(gOtaErr, why, sizeof(gOtaErr) - 1); gOtaErr[sizeof(gOtaErr) - 1] = 0;
  gOtaState = 3;
}
static bool otaIsMultipart() {
  // Content-Type is requested via collectHeaders(); "" when not sent.
  return server.header("Content-Type").startsWith("multipart/");
}
static void apiOtaDone() {
  if (!authed()) return needAuth();
  if (!otaIsMultipart()) // plain POST without a multipart body: nothing was uploaded
    return server.send(400, "application/json", "{\"ok\":false,\"err\":\"multipart\"}");
  bool ok = otaUploadOk && !Update.hasError();
  otaUploadOk = false; // an empty POST must not reboot the device
  if (ok) { gOtaPct = 100; gOtaTotal = gOtaBytes; gOtaState = 2; } // panel: "done, rebooting"
  else if (gOtaState != 3) otaFail("未接到固件数据");
  server.send(ok ? 200 : 500, "application/json",
              ok ? "{\"ok\":true,\"note\":\"rebooting\"}" : "{\"ok\":false}");
  if (ok) otaReboot = true;
}
static void apiOtaUpload() {
  // arduino-esp32 4.x WebServer also calls the upload callback as the
  // raw-body callback for non-multipart POSTs; _currentUpload is null there,
  // so server.upload() would dereference null. Ignore anything non-multipart.
  if (!otaIsMultipart()) return;
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    otaUploadOk = false; otaHeadChecked = false; otaHeadOk = false;
    gOtaState = 0; gOtaPct = 0; gOtaBytes = 0; gOtaTotal = 0; gOtaErr[0] = 0;
    { const char* fn = up.filename.c_str(); size_t k = 0;
      for (; fn[k] && k + 1 < sizeof(gOtaName); k++) gOtaName[k] = (fn[k] >= 32 && fn[k] < 127) ? fn[k] : '_';
      gOtaName[k] = 0; }
    gOtaState = 1; // panel shows the progress dialog even if auth/begin fails below
    if (!authed()) { otaFail("未登录"); return; }
    int cl = server.clientContentLength();
    if (cl > 512) gOtaTotal = (uint32_t)cl; // includes the ~200 B multipart envelope; pct clamped to 100
    Serial.printf("net: OTA start %s (%d bytes)\n", up.filename.c_str(), cl);
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) { Update.printError(Serial); otaFail("Flash 写入错误"); }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (!authed()) { if (Update.isRunning()) Update.abort(); otaFail("未登录"); return; }
    gOtaBytes = (uint32_t)up.totalSize + (uint32_t)up.currentSize;
    if (gOtaTotal > 0) {
      uint32_t pct = (uint32_t)((uint64_t)gOtaBytes * 100u / gOtaTotal);
      gOtaPct = (uint8_t)(pct > 100 ? 100 : pct);
    }
    if (!otaHeadChecked && up.currentSize >= 0x24) {
      // ESP app image carries esp_app_desc magic 0xABCD5432 at 0x20;
      // a factory image starts with the bootloader and has none there.
      // Size alone cannot tell them apart (both ~2 MB).
      otaHeadChecked = true;
      uint32_t magic; memcpy(&magic, up.buf + 0x20, 4);
      otaHeadOk = (up.buf[0] == 0xE9 && magic == 0xABCD5432);
      if (!otaHeadOk) { if (Update.isRunning()) Update.abort();
        Serial.println("net: OTA rejected, not an app image (factory?)");
        otaFail("不是 app 固件"); return; }
    }
    if (up.totalSize > 0x600000) { // > app partition
      if (Update.isRunning()) Update.abort();
      Serial.println("net: OTA rejected, file larger than app partition");
      otaFail("文件超过上限"); return;
    }
    if (Update.isRunning() && Update.write(up.buf, up.currentSize) != up.currentSize) {
      Update.printError(Serial); Update.abort(); otaFail("写入 Flash 错误");
    }
  } else if (up.status == UPLOAD_FILE_END) {
    if (!authed()) { if (Update.isRunning()) Update.abort(); otaFail("未登录"); return; }
    gOtaBytes = (uint32_t)up.totalSize;
    if (Update.isRunning() && Update.end(true)) {
      otaUploadOk = up.totalSize > 0 && otaHeadOk;
      if (otaUploadOk) { gOtaPct = 100; gOtaTotal = gOtaBytes; }
      else otaFail("固件校验错误");
      Serial.printf("net: OTA done %u bytes\n", (unsigned)up.totalSize);
    } else { Update.printError(Serial); otaFail("固件校验错误"); }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    Serial.println("net: OTA aborted");
    otaFail("传输中断");
  }
}

// ---------- admin page (neumorphism, matches device UI) ----------
static const char INDEX_HTML[] PROGMEM = R"HTML(<!doctype html><html lang="zh"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover"><title>青桔温控后台</title>
<style>
*{box-sizing:border-box}html{scroll-behavior:smooth}
body{margin:0;color:#2E3A47;font-family:system-ui,-apple-system,"PingFang SC","Microsoft YaHei",sans-serif;padding:18px 14px 36px;background:linear-gradient(160deg,#EDF1F6,#DFE5ED 55%,#D8DFE9)}
.wrap{max-width:940px;margin:auto}
header{display:flex;align-items:center;gap:10px;flex-wrap:wrap;margin:2px 2px 14px}
h1{font-size:25px;margin:0;letter-spacing:.5px}h1 small{color:#7A8794;font-size:13px;font-weight:400}
nav{position:sticky;top:10px;z-index:5;display:flex;gap:8px;overflow-x:auto;padding:8px;margin-bottom:18px;background:rgba(232,236,242,.92);backdrop-filter:blur(8px);border:1px solid #fff;border-radius:18px;box-shadow:6px 6px 14px #B4BCC8,-6px -6px 14px #fff;scrollbar-width:none}
nav button{flex:0 0 auto;border:0;cursor:pointer;font-family:inherit;color:#2E3A47;text-decoration:none;padding:9px 16px;border-radius:999px;background:#D9DFE8;font-size:14px;box-shadow:inset 2px 2px 5px #BFC8D4,inset -2px -2px 5px #fff;transition:.15s}
nav button:active,nav button.on{background:#3B82F6;color:#fff;box-shadow:3px 3px 8px #A9B6C6}
.card{background:#E8ECF2;border:1px solid #fff;border-radius:22px;box-shadow:7px 7px 16px #B4BCC8,-7px -7px 16px #fff;padding:20px;margin-bottom:18px;scroll-margin-top:84px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:14px}
.grid>div{background:#E2E7EF;border-radius:16px;padding:14px 16px;box-shadow:inset 3px 3px 7px #C2CAD6,inset -3px -3px 7px #fff}
.big{font-size:50px;font-weight:780;line-height:1.05;letter-spacing:-1px}.unit{color:#7A8794;font-size:16px;letter-spacing:0}
.lbl{color:#7A8794;font-size:13px;margin-top:3px}.val{font-size:27px;font-weight:680}
.orange{color:#F97316}.blue{color:#3B82F6}.red{color:#DC2626}.green{color:#16A34A}
button{background:linear-gradient(145deg,#4A8DFF,#2F6FE4);color:#fff;border:0;border-radius:14px;padding:11px 18px;font-size:15px;cursor:pointer;box-shadow:3px 3px 9px #A9B6C6,-2px -2px 6px #fff;min-height:46px;transition:.12s}
button:active{transform:translateY(1px);box-shadow:inset 2px 2px 6px #0003}button:disabled{opacity:.45;cursor:not-allowed}
button.ghost{background:#E8ECF2;color:#2E3A47;border:1px solid #fff;box-shadow:3px 3px 8px #B4BCC8,-3px -3px 8px #fff}
button.danger{background:linear-gradient(145deg,#E5484D,#C81E1E)}
input,select{background:#DCE2EB;border:1px solid #fff;border-radius:12px;padding:10px 12px;font-size:16px;width:100%;color:#2E3A47;min-height:46px;box-shadow:inset 3px 3px 6px #C2CAD6,inset -3px -3px 6px #fff}
input:focus,select:focus{outline:2px solid #3B82F6;outline-offset:1px}input:disabled,select:disabled{opacity:.55}
.row{display:grid;grid-template-columns:1fr 160px;gap:12px;align-items:center;margin:10px 0}
.row .hint{grid-column:1/-1;color:#7A8794;font-size:12px;margin-top:-4px}
h2{font-size:18px;margin:2px 0 14px;display:flex;align-items:center;gap:9px}
h2:before{content:"";width:5px;height:20px;border-radius:3px;background:#3B82F6;box-shadow:2px 2px 5px #B4BCC8}
.dirty{color:#F97316;font-size:12px;font-weight:400}
canvas{width:100%;height:200px;display:block;margin-top:14px;background:#E2E7EF;border-radius:16px;box-shadow:inset 3px 3px 7px #C2CAD6,inset -3px -3px 7px #fff;padding:6px}
#msg{position:fixed;left:50%;bottom:24px;transform:translateX(-50%);background:#2E3A47;color:#fff;padding:12px 20px;border-radius:14px;display:none;z-index:20;max-width:92vw;text-align:center;box-shadow:0 10px 28px #0004}
.pill{display:inline-block;padding:5px 13px;border-radius:999px;background:#D6DCE6;font-size:13px;box-shadow:inset 2px 2px 5px #BFC8D4,inset -2px -2px 5px #fff}
.pill.ok{background:#DCFCE7;color:#166534}.pill.bad{background:#FEE2E2;color:#991B1B}
.actions{display:flex;gap:10px;flex-wrap:wrap;margin-top:14px}.actions button{flex:1 1 150px}
.tctl{display:flex;align-items:center;gap:6px;justify-content:flex-end}
.tctl .tseg{width:58px;min-height:46px;padding:0 6px;font-size:24px;font-weight:700;font-variant-numeric:tabular-nums;text-align:center;border-radius:12px;background:#DCE2EB;color:#2E3A47;border:1px solid #fff;box-shadow:inset 3px 3px 6px #C2CAD6,inset -3px -3px 6px #fff;outline:none}
.tctl .tseg:focus{background:#3B82F6;color:#fff;box-shadow:3px 3px 8px #A9B6C6,inset 0 0 0 2px #fff6}
.tctl .tcolon{font-size:24px;font-weight:700;color:#7A8794}
.tctl input:disabled{opacity:.5}
@media(max-width:560px){.tctl .tseg{width:52px;font-size:21px}}
.switch{display:flex;align-items:center;gap:10px;justify-content:flex-end}.switch input{width:54px;height:31px;accent-color:#3B82F6;min-height:0;box-shadow:none}
input[type=range]{padding:0;accent-color:#3B82F6;box-shadow:none}.rangeWrap{display:grid;grid-template-columns:1fr 66px;gap:8px;align-items:center}
progress{width:100%;height:14px;accent-color:#3B82F6}.legend{display:flex;gap:16px;color:#7A8794;font-size:13px;flex-wrap:wrap;margin-top:10px}
.dot{display:inline-block;width:18px;height:4px;border-radius:2px;vertical-align:middle;margin-right:5px}
.locked{opacity:.62}.segRow{display:grid;grid-template-columns:44px 1fr 128px;gap:10px;align-items:center;margin:8px 0}.segRow .segNo{color:#7A8794;font-size:14px}.tabpage{display:none}.tabpage.on{display:block;animation:fadein .18s ease}@keyframes fadein{from{opacity:.35;transform:translateY(4px)}to{opacity:1;transform:none}}
.grp{color:#7A8794;font-size:13px;font-weight:700;letter-spacing:1px;margin:18px 2px 4px}.grp:first-child{margin-top:2px}
.hero{display:grid;grid-template-columns:1.5fr 1fr;gap:14px}.hero .main{background:#E2E7EF;border-radius:16px;padding:20px;box-shadow:inset 3px 3px 7px #C2CAD6,inset -3px -3px 7px #fff}
.hero .side{display:grid;gap:14px}.hero .side>div{background:#E2E7EF;border-radius:16px;padding:13px 16px;box-shadow:inset 3px 3px 7px #C2CAD6,inset -3px -3px 7px #fff}
.hero .big{font-size:72px}.outbar{height:8px;border-radius:4px;background:#D6DCE6;box-shadow:inset 2px 2px 4px #BFC8D4;overflow:hidden;margin-top:8px}
.outbar i{display:block;height:100%;background:linear-gradient(90deg,#FB923C,#F97316);border-radius:4px;transition:width .4s}
@media(max-width:560px){.hero{grid-template-columns:1fr}.hero .big{font-size:56px}}
.foot{color:#7A8794;font-size:12px;text-align:center;margin-top:6px}
@media(max-width:560px){body{padding:12px 10px 30px}.card{padding:15px;border-radius:19px}.big{font-size:42px}.val{font-size:23px}.grid{grid-template-columns:1fr 1fr;gap:10px}.grid>div{padding:12px}.row{grid-template-columns:1fr 128px}h1{font-size:21px}canvas{height:170px}}

/* r19 精细打磨：令牌/层级/控件一致/触控/反馈 */
:root{--txt:#2E3A47;--dim:#71808F;--blue:#3B82F6;--orange:#F97316;--red:#DC2626;--green:#16A34A;--line:#D3DAE4;--r:20px}
body{font-size:15px;line-height:1.5;font-variant-numeric:tabular-nums;padding:20px 16px calc(40px + env(safe-area-inset-bottom))}
::selection{background:#BFDBFE}
header{gap:8px;margin:0 2px 16px}h1{font-size:24px;font-weight:750}h1 small{font-size:12.5px;margin-left:2px}
.pill{font-size:12.5px;padding:6px 12px;max-width:100%;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
nav{top:12px;padding:6px;gap:6px;margin-bottom:16px;border-radius:16px}
nav button{min-height:46px;padding:10px 14px;font-size:14.5px;font-weight:600;-webkit-tap-highlight-color:transparent}
@media(min-width:561px){nav button{flex:1 1 0}}
.card{padding:22px;border-radius:var(--r);margin-bottom:16px}
h2{font-size:17px;font-weight:720;margin:0 0 6px;flex-wrap:wrap}h2:before{height:18px}
.grp{font-size:12.5px;margin:20px 2px 2px;padding-top:14px;border-top:1px solid var(--line)}
.grp:first-child{margin-top:6px;padding-top:0;border-top:0}
.row{min-height:56px;margin:0;padding:8px 0;border-bottom:1px solid #DCE2EB;column-gap:16px}
.row>span:first-child{font-weight:560}
.row:last-of-type{border-bottom:0}
.lbl{font-size:12.5px;line-height:1.55}
button{min-height:48px;padding:11px 18px;font-size:15px;font-weight:650;border-radius:13px;-webkit-tap-highlight-color:transparent}
button:focus-visible,input:focus-visible,select:focus-visible{outline:2.5px solid var(--blue);outline-offset:2px}
button.busy{opacity:.65;pointer-events:none}
.actions{gap:10px;margin-top:16px}.actions button{flex:1 1 140px}.actions button:first-child{flex:1.5 1 170px}
input,select{min-height:48px;padding:10px 13px;border-radius:12px;font-size:16px}
input::placeholder{color:#93A1AF}
input[type=number]{text-align:right}
select{appearance:none;-webkit-appearance:none;padding-right:36px;background-image:url("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='12' height='8'%3E%3Cpath d='M1 1l5 5 5-5' fill='none' stroke='%2371808F' stroke-width='2' stroke-linecap='round'/%3E%3C/svg%3E");background-repeat:no-repeat;background-position:right 14px center}
input.invalid{outline:2.5px solid var(--red);outline-offset:1px;background:#FDECEC}
input[type=file]{padding:9px 12px;font-size:14px}
.switch{min-height:48px;padding-left:12px}
.switch input{appearance:none;-webkit-appearance:none;width:54px;height:32px;border-radius:999px;background:#CBD4E0;border:1px solid #fff;box-shadow:inset 2px 2px 5px #AEB9C8,inset -2px -2px 5px #fff;position:relative;cursor:pointer;transition:background .18s;flex:0 0 auto}
.switch input:before{content:"";position:absolute;top:2px;left:2px;width:26px;height:26px;border-radius:50%;background:linear-gradient(145deg,#fff,#E4EAF2);box-shadow:2px 2px 5px #9AA8BA;transition:left .18s}
.switch input:checked{background:var(--blue)}
.switch input:checked:before{left:24px}
.switch input:disabled{opacity:.45;cursor:not-allowed}
input[type=range]{-webkit-appearance:none;appearance:none;height:32px;background:transparent;border:0;box-shadow:none;min-height:48px}
input[type=range]::-webkit-slider-runnable-track{height:8px;border-radius:4px;background:#CBD4E0;box-shadow:inset 2px 2px 4px #AEB9C8}
input[type=range]::-webkit-slider-thumb{-webkit-appearance:none;width:28px;height:28px;margin-top:-10px;border-radius:50%;background:linear-gradient(145deg,#5B9BFF,#2F6FE4);border:2px solid #fff;box-shadow:2px 2px 6px #9AA8BA;cursor:pointer}
input[type=range]::-moz-range-track{height:8px;border-radius:4px;background:#CBD4E0}
input[type=range]::-moz-range-thumb{width:24px;height:24px;border-radius:50%;background:#3B82F6;border:2px solid #fff;cursor:pointer}
.rangeWrap{grid-template-columns:1fr 72px;gap:10px}
.dirty{font-size:12px;font-weight:650;color:#C2410C;background:#FFEDD5;padding:3px 9px;border-radius:999px}
.dirty:empty{display:none}
.locked{opacity:.72}
.locked h2:after{content:"需登录";font-size:11.5px;font-weight:650;color:#92400E;background:#FEF3C7;padding:3px 9px;border-radius:999px;margin-left:auto}
.hero{gap:16px}.hero .main{padding:22px;border-radius:18px}.hero .side{gap:12px}
.hero .side>div{padding:14px 16px;border-radius:18px}
.hero .big{font-size:74px;font-weight:800}
.val{font-size:26px;font-weight:720;line-height:1.25}
canvas{height:212px;margin-top:16px;border-radius:18px}
.legend{gap:8px 18px;font-size:12.5px;margin-top:10px;align-items:center}
.legend .spacer{flex:1}
#monProg{margin-top:12px;padding:11px 14px;border-radius:13px;background:#E2E7EF;box-shadow:inset 2px 2px 5px #C2CAD6,inset -2px -2px 5px #fff}
.segRow{margin:0;padding:7px 0;border-bottom:1px solid #DCE2EB;min-height:58px}
.segHead{min-height:34px;padding:2px 0 6px;color:var(--dim);font-size:12.5px;font-weight:650;border-bottom:1px solid var(--line)}
.segHead span:nth-child(2){text-align:right;padding-right:6px}.segHead span:nth-child(3){text-align:center}
#progCard.off #progSegs,#progCard.off #progCv{opacity:.45}
#msg{bottom:calc(22px + env(safe-area-inset-bottom));padding:13px 20px 13px 16px;border-radius:14px;font-size:14.5px;font-weight:600;opacity:0;transform:translate(-50%,8px);transition:opacity .2s,transform .2s;pointer-events:none}
#msg.show{opacity:1;transform:translate(-50%,0)}
#msg:before{content:"✓";display:inline-flex;align-items:center;justify-content:center;width:21px;height:21px;border-radius:50%;background:var(--green);color:#fff;font-size:12px;margin-right:9px;vertical-align:-4px}
#msg.err:before{content:"!";background:var(--red);font-weight:800}
progress{height:16px;margin-top:12px}
.foot{margin-top:10px}
@media(max-width:560px){body{padding:14px 10px calc(32px + env(safe-area-inset-bottom))}
 .card{padding:17px 15px;border-radius:18px}nav{top:8px}nav button{flex:1 0 auto;min-width:62px;padding:10px 10px;font-size:14px}
 .row{grid-template-columns:1fr 132px;column-gap:12px}.hero .big{font-size:58px}canvas{height:182px}
 .segRow{grid-template-columns:40px 1fr 118px;gap:8px}.actions button{flex:1 1 128px}h1{font-size:21px}}
@media(prefers-reduced-motion:reduce){*{animation:none!important;transition:none!important}html{scroll-behavior:auto}}
</style></head><body><div class="wrap">
<header><h1>青桔温控 <small id="ver"></small></h1><span class="pill" id="wifi">连接中…</span><span class="pill" id="authPill">未登录</span></header>
<nav id="tabs" role="tablist" aria-label="后台栏目"><button data-tab="monitor" role="tab" aria-selected="true" class="on" onclick="showTab('monitor')">监控</button><button data-tab="params" role="tab" aria-selected="false" onclick="showTab('params')">参数</button><button data-tab="prog" role="tab" aria-selected="false" onclick="showTab('prog')">程序段</button><button data-tab="system" role="tab" aria-selected="false" onclick="showTab('system')">系统</button><button data-tab="eng" role="tab" aria-selected="false" onclick="showTab('eng')">工程</button></nav>

<div class="tabpage on" id="tab-monitor"><section class="card" id="status">
<div class="hero"><div class="main"><div class="lbl">当前温度</div><div class="big" id="pv">--.-<span class="unit"> ℃</span></div><div class="lbl" id="delta"></div></div>
<div class="side"><div><div class="lbl">设定温度</div><div class="val blue" id="sp">--</div><div class="lbl" id="alarmRange"></div></div>
<div><div class="lbl">输出</div><div class="val orange" id="out">--</div><div class="outbar"><i id="outBar" style="width:0%"></i></div><div class="lbl" id="timer"></div></div>
<div><div class="lbl">状态</div><div class="val" id="st">--</div><div class="lbl" id="uptime"></div></div></div></div>
<canvas id="cv"></canvas><div class="legend"><span><i class="dot" style="background:#F97316"></i>当前温度</span><span><i class="dot" style="background:#3B82F6"></i>设定温度</span><span class="spacer"></span><span>纵轴 ℃ · 横轴最近 20 分钟</span></div>
<div class="lbl" id="monProg" style="display:none"></div>
<div class="actions"><button class="ghost" id="runBtn" onclick="toggleRun()">启停</button></div>
</section></div>

<div class="tabpage" id="tab-params"><section class="card" id="paramsCard"><h2>参数 <span class="dirty" id="pDirty"></span></h2><div id="params"></div>
<div class="actions"><button id="saveP" onclick="saveParams()">保存参数</button><button class="ghost" onclick="loadParams(true)">重新读取</button></div></section></div><div class="tabpage" id="tab-prog"><section class="card" id="progCard"><h2>程序段（斜坡-保温） <span class="dirty" id="progDirty"></span></h2>
<div class="row"><span>程序段开关</span><span class="switch"><input id="progEnabled" type="checkbox" onchange="progEnabledChanged()"></span></div>
<div class="lbl" id="progState">未运行</div>
<div class="row"><span>配方</span><select id="progRecipe" onchange="progRecipeChanged()">
<option value="0">配方1</option><option value="1">配方2</option><option value="2">配方3</option><option value="3">配方4</option></select></div>
<div class="row"><span>段数</span><input id="progSegCount" type="number" min="1" max="16" step="1" onchange="progRender()"></div>
<canvas id="progCv" style="height:150px"></canvas>
<div class="legend"><span><i class="dot" style="background:#3B82F6"></i>程序曲线预览（目标温度随时间）</span></div>
<div id="progSegs" style="margin-top:12px"></div>
<div class="row"><span>等待带（到温才切段）</span><span class="switch"><input id="progWait" type="checkbox"></span></div>
<div class="row"><span>等待带宽 ℃</span><input id="progWaitBand" type="number" min="0.5" max="50" step="0.5"></div>
<div class="row"><span>断电恢复</span><span class="switch"><input id="progResume" type="checkbox"></span></div>
<div class="actions"><button id="progSaveBtn" onclick="progSave()">保存配方</button><button class="ghost" onclick="loadProgram(true)">重新读取</button></div>
<div class="actions"><button onclick="progCmd('start')">启动</button><button class="ghost" onclick="progCmd('pause')">暂停</button><button class="ghost" onclick="progCmd('resume')">继续</button><button class="ghost" onclick="progCmd('skip')">跳段</button><button class="danger" onclick="progCmd('stop')">停止</button></div>
<div class="lbl">每段：目标温度 + 时长（时:分）。设定值在段内线性升降到目标，保温段目标与上段相同。00:00 的段跳过。程序结束自动关输出。</div></section></div><div class="tabpage" id="tab-system"><section class="card" id="accountCard"><h2>账户</h2><div id="loginBox">
<div class="row"><input id="pw" type="password" autocomplete="current-password" placeholder="管理密码（默认 admin123）"><button id="loginBtn" onclick="login()">登录</button></div></div>
<div id="accountBox" hidden>
<div class="row"><input id="pw2" type="password" autocomplete="new-password" placeholder="新管理密码（至少 4 位）"><button class="ghost" onclick="chpw()">改密码</button></div>
<div class="actions"><button class="ghost" onclick="logout()">退出登录</button></div></div>
<div class="lbl">状态与曲线可直接查看；修改参数、配网、工程设置和 OTA 需要登录。</div></section><section class="card" id="sysCard"><h2>显示与声音 <span class="dirty" id="sDirty"></span></h2><div id="sysParams"></div>
<div class="actions"><button id="saveSysBtn" onclick="saveSys()">保存</button><button class="ghost" onclick="loadParams(true)">重新读取</button><button class="ghost" onclick="restartDev()">重启设备</button></div></section><section class="card" id="wifiCard"><h2>WiFi 配网</h2>
<div class="row"><select id="ssidSel"><option value="">先扫描或手动输入 SSID</option></select><button class="ghost" id="scanBtn" onclick="scan()">扫描</button></div>
<div class="row"><input id="ssid" autocomplete="off" placeholder="SSID"><input id="wpass" type="password" autocomplete="off" placeholder="WiFi 密码"></div>
<div class="actions"><button id="wifiSaveBtn" onclick="saveWifi()">保存并连接</button></div>
<div class="lbl">保存后设备会连接新 WiFi；后台地址可能变化，请在设备设置页查看新 IP。</div></section><section class="card" id="otaCard"><h2>固件 OTA 升级</h2>
<div class="row"><input id="fw" type="file" accept=".bin"><button id="otaBtn" onclick="ota()">上传升级</button></div>
<progress id="otaProg" value="0" max="100" hidden></progress><div class="lbl" id="otaText">上传 app 固件（非 factory 整包）；升级后自动重启。</div></section></div><div class="tabpage" id="tab-eng"><section class="card" id="engCard"><h2>工程参数 <span class="dirty" id="eDirty"></span></h2><div id="eng"></div>
<div class="actions"><button id="saveEngBtn" onclick="saveEng()">保存工程参数</button><button class="ghost" onclick="loadEng(true)">重新读取</button><button class="ghost" onclick="autoTune()">启动自整定</button></div>
<div class="lbl">波特率 / 校验位改后重启生效。自整定期间请勿断电，并确保负载可安全升温。</div></section></div>
<div class="foot">青桔温控 · 局域网后台</div></div><div id="msg" role="status" aria-live="polite"></div>
<script>
const $=id=>document.getElementById(id);
function showTab(t){document.querySelectorAll('.tabpage').forEach(e=>e.classList.toggle('on',e.id=='tab-'+t));
 document.querySelectorAll('#tabs button').forEach(b=>{b.classList.toggle('on',b.dataset.tab==t);b.setAttribute('aria-selected',b.dataset.tab==t)});
 history.replaceState(null,'','#'+t);if(t=='monitor')drawCurve();if(t=='prog')drawProgCurve()}let authed=false,run=true,lastHist=null,lastStatus=null,pLoaded=false,eLoaded=false,loadedTimer=null,pSnap=null,eSnap=null,sSnap=null;
function msg(t,ms=2800,kind){const m=$('msg');m.textContent=t;
 const err=kind?kind=='err':/失败|错误|请先|必须|超出|至少|锁定|失效|中断|请输入|先选/.test(t);
 m.className=err?'err':'';m.style.display='block';requestAnimationFrame(()=>m.classList.add('show'));
 clearTimeout(m._t);m._t=setTimeout(()=>{m.classList.remove('show');setTimeout(()=>m.style.display='none',220)},ms)}
function busy(id,label){const b=$(id);if(!b)return()=>{};const old=b.textContent;
 b.disabled=true;b.classList.add('busy');b.textContent=label||'保存中…';
 return()=>{b.disabled=false;b.classList.remove('busy');b.textContent=old}}
addEventListener('beforeunload',e=>{if($('pDirty').textContent||$('sDirty').textContent||$('eDirty').textContent||$('progDirty').textContent){e.preventDefault();e.returnValue=''}});
async function jget(u){const r=await fetch(u,{cache:'no-store'});if(!r.ok)throw new Error(r.status);return r.json()}
async function jpost(u,o){const r=await fetch(u,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(o)});
 if(r.status==429){msg('登录失败次数过多，已锁定 60 秒');throw new Error('locked')}
 if(r.status==401){setAuth(false);msg('登录已失效，请重新登录');throw new Error('auth')}
 if(!r.ok){msg('操作失败');throw new Error(r.status)}return r.json()}
function setAuth(v){authed=v;$('authPill').textContent=v?'已登录':'未登录';$('authPill').className='pill '+(v?'ok':'');
 $('loginBox').hidden=v;$('accountBox').hidden=!v;
 document.querySelectorAll('#progCard,#paramsCard,#sysCard,#wifiCard,#engCard,#otaCard').forEach(c=>c.classList.toggle('locked',!v));
 document.querySelectorAll('#progCard input,#progCard select,#params input,#params select,#params .tctl input,#sysParams input,#eng input,#eng select,#ssid,#wpass,#ssidSel,#fw').forEach(e=>e.disabled=!v);progApplyEnabled();
 if(v&&!eLoaded)loadEng(false)}
const FAULT={0:'',1:'采集模块离线',2:'传感器断线/超范围',3:'IO模块离线'};
function fmtTimer(s){const h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;return (h?h+' 小时 ':'')+(h||m?m+' 分 ':'')+x+' 秒'}
function fmtUp(s){if(s<60)return'运行 '+s+' 秒';if(s<3600)return'运行 '+Math.floor(s/60)+' 分钟';return'运行 '+(s/3600).toFixed(1)+' 小时'}
async function status(){if(document.hidden)return;try{const s=await jget('/api/status');lastStatus=s;
 $('ver').textContent=s.version;run=s.run;
 const w=$('wifi');w.textContent=s.wifi.connected?('WiFi '+s.wifi.ssid+' · '+s.wifi.ip+' · '+s.wifi.rssi+'dBm'):('配网热点 '+s.wifi.apName+' · '+s.wifi.ip);
 w.className='pill '+(s.wifi.connected?'ok':'bad');w.title=w.textContent;
 $('pv').innerHTML=(s.pv==null?'--.-':s.pv.toFixed(1))+'<span class="unit"> ℃</span>';
 $('delta').textContent=s.delta==null?'传感器无数据':(Math.abs(s.delta)<0.05?'已到达设定温度':(s.delta>0?'还差 '+s.delta.toFixed(1)+' ℃':'已高出 '+(-s.delta).toFixed(1)+' ℃'));
 $('sp').textContent=(s.progState?s.progSp:s.sp).toFixed(1)+' ℃';$('alarmRange').textContent='报警 '+s.alarmLo.toFixed(0)+' ~ '+s.alarmHi.toFixed(0)+' ℃';
 $('out').textContent=s.output+' %';$('outBar').style.width=Math.min(100,Math.max(0,s.output))+'%';$('timer').textContent=s.timerEnable?(s.timerSec>0?'定时剩余 '+fmtTimer(s.timerSec):'定时模式已开'):'';
 const st=$('st');st.textContent=s.fault?(FAULT[s.fault]||'报警'):(s.alarmAny?'报警':(s.outOn?(s.coolingMode?'制冷中':'加热中'):(s.run?'运行中':'已停止')));
 st.className='val '+((s.fault||s.alarmAny)?'red':s.outOn?'orange':s.run?'green':'');
 $('uptime').textContent=fmtUp(s.uptime);
 const PST=['未运行','运行中','已暂停','已完成'],PTY={'1':'升温','0':'保温','-1':'降温'};
 const _pt=!s.progEnabled?'':s.progState?(('配方'+(s.progRecipe+1)+' 第'+(s.progSeg+1)+'段 '+(PTY[s.progSegType]||'')+(s.progWaiting?' 等待到温':'')+' · 本段剩余 '+fmtTimer(s.progSegRemainSec)+' · 总剩余 '+fmtTimer(s.progTotalRemainSec)+' · ')+PST[s.progState]):'';$('monProg').textContent=_pt?('程序段：'+_pt):'';$('monProg').style.display=_pt?'block':'none';if($('progState'))$('progState').textContent=!s.progEnabled?'程序段开关未打开（设备设置页或上方开关打开）':s.progState?(('配方'+(s.progRecipe+1)+' 第'+(s.progSeg+1)+'段 '+(PTY[s.progSegType]||'')+(s.progWaiting?' 等待到温':'')+' · 本段剩余 '+fmtTimer(s.progSegRemainSec)+' · 总剩余 '+fmtTimer(s.progTotalRemainSec)+' · ')+PST[s.progState]):'未运行';$('runBtn').textContent=s.run?'停止运行':'启动运行';$('runBtn').className=s.run?'danger':'';
 if(s.authed!==authed)setAuth(s.authed);
}catch(e){$('wifi').textContent='设备无响应';$('wifi').className='pill bad'}}
function drawCurve(){const h=lastHist;if(!h)return;const c=$('cv'),dpr=devicePixelRatio||1;
 const W=c.clientWidth,H=c.clientHeight;if(!W)return;if(c.width!=W*dpr){c.width=W*dpr;c.height=H*dpr}
 const x=c.getContext('2d');x.setTransform(dpr,0,0,dpr,0,0);x.clearRect(0,0,W,H);
 const pts=h.pts.filter(v=>v!=null);x.fillStyle='#7A8794';x.font='12px sans-serif';
 if(!pts.length){x.textAlign='center';x.font='13px sans-serif';
  x.fillText('暂无曲线数据',W/2,H/2-6);x.fillText('传感器有数据后自动绘制',W/2,H/2+16);x.textAlign='left';return}
 const spv=(h.spPts||[]).filter(v=>v!=null);
 let mn=Math.min(...pts,h.sp,...spv),mx=Math.max(...pts,h.sp,...spv);const m=Math.max(2,(mx-mn)*.12);mn-=m;mx+=m;
 const L=42,R=8,T=12,B=24,Y=v=>T+(mx-v)/(mx-mn)*(H-T-B),X=i=>L+i/239*(W-L-R);
 x.strokeStyle='#C9D2DD';x.lineWidth=1;x.fillStyle='#7A8794';
 for(let i=0;i<=4;i++){const v=mn+(mx-mn)*i/4,y=Y(v);x.beginPath();x.moveTo(L,y);x.lineTo(W-R,y);x.stroke();x.fillText(v.toFixed(0),4,y+4)}
 x.fillText('℃',4,T-2);
 [-20,-15,-10,-5,0].forEach(min=>{const px=X((min+20)/20*239);
  x.strokeStyle='#E1E8F0';x.beginPath();x.moveTo(px,T);x.lineTo(px,H-B);x.stroke();
  x.fillStyle='#7A8794';x.textAlign=min==0?'right':min==-20?'left':'center';
  x.fillText(min==0?'现在':min+'分',px,H-6)});x.textAlign='left';
 x.strokeStyle='#3B82F6';x.setLineDash([6,5]);x.beginPath();
 if(h.spPts&&h.spPts.some(v=>v!=null)){let st=false;h.spPts.forEach((v,i)=>{if(v==null){st=false;return}
  const px=X(i),py=Y(v);if(!st){x.moveTo(px,py);st=true}else x.lineTo(px,py)})}
 else{x.moveTo(L,Y(h.sp));x.lineTo(W-R,Y(h.sp))}x.stroke();x.setLineDash([]);
 x.strokeStyle='#F97316';x.lineWidth=2.5;x.lineJoin='round';x.beginPath();let started=false,last=null;
 h.pts.forEach((v,i)=>{if(v==null){started=false;return}const px=X(i),py=Y(v);last=[px,py];
  if(!started){x.moveTo(px,py);started=true}else x.lineTo(px,py)});x.stroke();
 if(last){x.fillStyle='#F97316';x.beginPath();x.arc(last[0],last[1],4,0,7);x.fill()}}
async function curve(){if(document.hidden)return;try{lastHist=await jget('/api/history');drawCurve()}catch(e){}}
addEventListener('resize',drawCurve);
const PDEF=['温度控制',
 ['setpoint','设定温度','℃','number',0.1],['alarmHi','报警上限','℃','number',0.1],['alarmLo','报警下限','℃','number',0.1],
 '定时停止',['timerEnable','定时模式','','switch'],['timer','定时停止','时:分（00:00=取消）','time']];
const SDEF=['显示',['brightness','屏幕亮度','%','range',1,10,100],['sleepMin','息屏时间','分钟（0=不息屏）','number',1,0,120],
 '声音',['volume','音量','%','range',1,0,100],['soundOn','提示声音','','switch'],['alarmBeep','报警蜂鸣','','switch']];
const BAUD=[9600,19200,38400,57600,115200],PAR=['无校验','偶校验','奇校验'],FMT=['整数÷10','整数÷100','整数','浮点32','无符号÷10'],BO=['ABCD','CDAB','BADC','DCBA'];
const EDEF=['PID 控制',
 ['kp','比例 P','','number',0.01],['ki','积分 I','','number',0.001],['kd','微分 D','','number',1],
 ['cycleSec','控制周期','秒','number',1,2,60],['outMax','输出上限','%','range',1,0,100],
 ['outMin','输出下限','%','range',1,0,100],['coolingMode','制冷模式','','switch'],
 '保护与校准',['spMin','设定下限','℃','number',1],['spMax','设定上限','℃','number',1],
 ['overTempCut','超温断电','','switch'],['alarmCoil','报警线圈','','switch'],['sensorOffset','温度修正','℃','number',0.01],['filterK','滤波系数','0.05~1','number',0.01,0.05,1],
 '对外通讯（从站）',['slaveId','从站地址','','number',1,1,247],['slaveBaud','从站波特率','','select',BAUD],['slaveParity','从站校验','','select',PAR],
 '采集模块（主站）',['acqId','采集模块地址','','number',1,1,247],['acqBaud','采集波特率','','select',BAUD],['acqParity','采集校验','','select',PAR],
 ['acqFunc','采集功能码','','select',[3,4]],['acqRegAddr','温度寄存器','','number',1,0,65535],
 ['acqFormat','数据格式','','select',FMT],['acqByteOrder','字节序','','select',BO],['acqScaleDiv','缩放除数','','number',1,1,1000],
 ['acqPollMs','轮询周期','ms','number',50,100,5000],['acqTimeoutMs','超时','ms','number',50,50,5000],['acqRetries','重试次数','','number',1,0,5],
 '输出 IO 模块',['ioId','IO模块地址','','number',1,1,247],['ioCoilAddr','加热线圈地址','','number',1,0,65535],
 ['ioAlarmAddr','报警线圈地址','','number',1,0,65535],['ioFunc','IO写功能码','','select',[5,6,15]]];
// 报警线圈是可选功能（默认关）：开关关时隐藏它的地址行，打开开关才显示
function engAlarmCoilVis(){const cb=$('e_alarmCoil'),f=$('e_ioAlarmAddr');if(!cb||!f)return;
 const row=f.closest('.row');if(row)row.style.display=cb.checked?'':'none'}
function field(def,prefix){if(typeof def=='string')return `<div class="grp">${def}</div>`;const[k,label,unit,type,a,b,c]=def,id=prefix+'_'+k;
 if(type=='switch')return `<div class="row"><span>${label}</span><span class="switch"><input id="${id}" type="checkbox" data-k="${k}"></span></div>`;
 if(type=='select'){const opts=a.map((v,i)=>`<option value="${Array.isArray(PAR)&&a===PAR||a===FMT||a===BO?i:v}">${v}</option>`).join('');
  return `<div class="row"><span>${label}</span><select id="${id}" data-k="${k}">${opts}</select></div>`}
 if(type=='time')return `<div class="row"><span>${label} <span class="lbl">${unit}</span></span><span class="tctl" id="${id}" data-k="${k}" data-v="00:00"><input class="tseg" data-seg="h" value="00" maxlength="2" inputmode="numeric" pattern="[0-9]*" aria-label="小时"><span class="tcolon">:</span><input class="tseg" data-seg="m" value="00" maxlength="2" inputmode="numeric" pattern="[0-9]*" aria-label="分钟"></span></div>`;
 if(type=='range')return `<div class="row"><span>${label}</span><span class="rangeWrap"><input id="${id}" data-k="${k}" type="range" min="${b}" max="${c}" step="${a}"><input id="${id}_n" type="number" min="${b}" max="${c}" step="${a}"></span></div>`;
 return `<div class="row"><span>${label}${unit?' <span class="lbl">'+unit+'</span>':''}</span><input id="${id}" data-k="${k}" type="number" step="${a}" ${b!==undefined?'min="'+b+'"':''} ${c!==undefined?'max="'+c+'"':''} inputmode="decimal"></div>`}
function build(el,def,prefix,dirtyId){el.innerHTML=def.map(d=>field(d,prefix)).join('');
 el.querySelectorAll('input,select').forEach(e=>e.addEventListener('input',()=>{e.classList.remove('invalid');
  if(e.type=='range'){const n=$(e.id+'_n');if(n)n.value=e.value}
  if(e.id.endsWith('_n')){const r=$(e.id.slice(0,-2));if(r)r.value=e.value}
  $(dirtyId).textContent='● 有未保存修改'}))}

function tctlSet(el,v){const m=/^(\d{2}):(\d{2})$/.exec(v||'');const h=m?Math.min(23,+m[1]):0,mi=m?Math.min(59,+m[2]):0;
 el.dataset.v=String(h).padStart(2,'0')+':'+String(mi).padStart(2,'0');
 el.querySelector('[data-seg=h]').value=String(h).padStart(2,'0');
 el.querySelector('[data-seg=m]').value=String(mi).padStart(2,'0')}
function tctlSync(el){let h=parseInt(el.querySelector('[data-seg=h]').value)||0;
 let m=parseInt(el.querySelector('[data-seg=m]').value)||0;
 h=Math.min(23,Math.max(0,h));m=Math.min(59,Math.max(0,m));
 el.dataset.v=String(h).padStart(2,'0')+':'+String(m).padStart(2,'0');return[h,m]}
function tctlInit(el){const hs=el.querySelector('[data-seg=h]'),ms=el.querySelector('[data-seg=m]');
 [hs,ms].forEach(inp=>{inp.addEventListener('focus',()=>inp.select());
  inp.addEventListener('input',()=>{inp.value=inp.value.replace(/\D/g,'').slice(0,2);
   tctlSync(el);if(el.closest('#paramsCard'))$('pDirty').textContent='● 有未保存修改';
   if(inp===hs&&inp.value.length==2)ms.focus()});
  inp.addEventListener('blur',()=>{const[h,m]=tctlSync(el);tctlSet(el,el.dataset.v)})})}
build($('params'),PDEF,'p','pDirty');build($('sysParams'),SDEF,'s','sDirty');build($('eng'),EDEF,'e','eDirty');
$('e_alarmCoil').addEventListener('change',engAlarmCoilVis);engAlarmCoilVis(); // must run AFTER build() created the rows
document.querySelectorAll('.tctl').forEach(tctlInit);
function fill(def,prefix,obj){def.forEach(d=>{if(typeof d=='string')return;const e=$(prefix+'_'+d[0]);if(!e)return;
 if(d[3]=='time'){tctlSet(e,obj.timer||'00:00');return}
 if(obj[d[0]]===undefined)return;
 if(e.type=='checkbox')e.checked=!!obj[d[0]];else e.value=obj[d[0]];
 const n=$(prefix+'_'+d[0]+'_n');if(n)n.value=obj[d[0]]})}
function collect(def,prefix){const o={};let bad='',badEl=null;
 def.forEach(d=>{if(typeof d=='string')return;const e=$(prefix+'_'+d[0]);if(!e)return;
  if(e.type=='checkbox'){o[d[0]]=e.checked?1:0;return}
  if(d[3]=='time'){const v=e.dataset.v||'00:00';if(!/^\d{2}:\d{2}$/.test(v)){bad=d[1];return}o[d[0]]=v;return}
  const v=parseFloat(e.value);if(isNaN(v)){bad=d[1];badEl=e;return}
  if(e.min!==''&&v<parseFloat(e.min)){bad=d[1];badEl=e}
  if(e.max!==''&&v>parseFloat(e.max)){bad=d[1];badEl=e}
  o[d[0]]=v});
 if(bad){if(badEl){badEl.classList.add('invalid');badEl.focus();badEl.scrollIntoView({block:'center',behavior:'smooth'})}
  throw new Error(bad+' 超出范围')}return o}

let progData=null,progLoaded=false,progShown=0;
function progSegRow(i,seg){const h=String(Math.floor(seg.durMin/60)).padStart(2,'0'),m=String(seg.durMin%60).padStart(2,'0');
 return `<div class="segRow"><span class="segNo">第${i+1}段</span><input data-seg="${i}" data-f="target" type="number" step="0.1" value="${seg.target}" aria-label="目标温度 ℃"><span class="tctl" data-seg="${i}"><input class="tseg" data-seg="h" value="${h}" maxlength="2" inputmode="numeric"><span class="tcolon">:</span><input class="tseg" data-seg="m" value="${m}" maxlength="2" inputmode="numeric"></span></div>`}
function progRender(){if(!progData)return;const r=progData.recipes[progShown];
 const n=Math.min(16,Math.max(1,parseInt($('progSegCount').value)||r.segCount));
 $('progSegs').innerHTML='<div class="segRow segHead"><span></span><span>目标温度 ℃</span><span>时长 时:分</span></div>'+r.segs.slice(0,n).map((s,i)=>progSegRow(i,s)).join('');
 $('progSegs').querySelectorAll('.tctl').forEach(el=>{el.dataset.v='';tctlInit(el);
  el.querySelectorAll('input').forEach(inp=>inp.addEventListener('input',()=>{progCollect();drawProgCurve()}))});
 $('progSegs').querySelectorAll('input[data-f=target]').forEach(inp=>inp.addEventListener('input',()=>{progCollect();drawProgCurve()}));
 progApplyEnabled();
 drawProgCurve()}
function progCollect(){if(!progData)return;const r=progData.recipes[progShown];
 r.segCount=Math.min(16,Math.max(1,parseInt($('progSegCount').value)||1));
 document.querySelectorAll('#progSegs input[data-f=target]').forEach(inp=>{
  const i=+inp.dataset.seg;if(r.segs[i])r.segs[i].target=parseFloat(inp.value)||0});
 document.querySelectorAll('#progSegs .tctl').forEach(el=>{
  const i=+el.dataset.seg;const[h,m]=tctlSync(el);if(r.segs[i])r.segs[i].durMin=h*60+m});
 $('progDirty').textContent='● 有未保存修改'}
function drawProgCurve(){if(!progData)return;const r=progData.recipes[progShown];
 const c=$('progCv'),dpr=devicePixelRatio||1,W=c.clientWidth,H=c.clientHeight;
 if(!W)return;if(c.width!=W*dpr){c.width=W*dpr;c.height=H*dpr}
 const x=c.getContext('2d');x.setTransform(dpr,0,0,dpr,0,0);x.clearRect(0,0,W,H);
 let t=0;const pts=[[0,lastStatus?lastStatus.sp:60]];
 for(let i=0;i<r.segCount;i++){const s=r.segs[i];if(!s.durMin)continue;t+=s.durMin;pts.push([t,s.target])}
 x.fillStyle='#7A8794';x.font='12px sans-serif';
 if(pts.length<2){x.textAlign='center';x.font='13px sans-serif';
  x.fillText('暂无有效段',W/2,H/2-6);x.fillText('给至少一段设置非 00:00 的时长',W/2,H/2+16);x.textAlign='left';return}
 let mn=Math.min(...pts.map(p=>p[1])),mx=Math.max(...pts.map(p=>p[1]));
 const mg=Math.max(2,(mx-mn)*.12);mn-=mg;mx+=mg;
 const L=42,R=8,T=12,B=24,Y=v=>T+(mx-v)/(mx-mn)*(H-T-B),X=v=>L+v/t*(W-L-R);
 x.strokeStyle='#C9D2DD';x.lineWidth=1;
 for(let i=0;i<=4;i++){const v=mn+(mx-mn)*i/4,y=Y(v);x.beginPath();x.moveTo(L,y);x.lineTo(W-R,y);x.stroke();x.fillText(v.toFixed(0),4,y+4)}
 x.fillText('℃',4,T-2);
 [0,.25,.5,.75,1].forEach(f=>{const px=X(t*f),mm=Math.round(t*f);
  x.strokeStyle='#E1E8F0';x.beginPath();x.moveTo(px,T);x.lineTo(px,H-B);x.stroke();
  x.fillStyle='#7A8794';x.textAlign=f==0?'left':f==1?'right':'center';
  x.fillText(Math.floor(mm/60)+':'+String(mm%60).padStart(2,'0'),px,H-6)});x.textAlign='left';
 x.strokeStyle='#3B82F6';x.lineWidth=2.5;x.lineJoin='round';x.beginPath();
 pts.forEach((p,i)=>i?x.lineTo(X(p[0]),Y(p[1])):x.moveTo(X(p[0]),Y(p[1])));x.stroke();
 x.fillStyle='#F97316';pts.forEach(p=>{x.beginPath();x.arc(X(p[0]),Y(p[1]),3.5,0,7);x.fill()})}
async function loadProgram(force){if(progLoaded&&!force&&$('progDirty').textContent)return;
 try{progData=await jget('/api/program');progLoaded=true;
  progShown=progData.curRecipe;$('progRecipe').value=progData.curRecipe;
  $('progSegCount').value=progData.recipes[progData.curRecipe].segCount;
  $('progEnabled').checked=!!progData.enabled;
  $('progWait').checked=!!progData.waitEnable;$('progWaitBand').value=progData.waitBand;
  $('progResume').checked=!!progData.resumeEnable;$('progDirty').textContent='';
  progRender();setAuth(authed)}catch(e){}}
function progRecipeChanged(){if(!progData)return;progCollect(); // collect into the OLD recipe first
 progShown=+$('progRecipe').value;const r=progData.recipes[progShown];
 $('progSegCount').value=r.segCount;progRender()}
function progPayload(){progCollect();const ri=progShown,r=progData.recipes[ri];
 return{enabled:$('progEnabled').checked?1:0,recipe:ri,segCount:r.segCount,waitEnable:$('progWait').checked?1:0,
  waitBand:parseFloat($('progWaitBand').value)||3,resumeEnable:$('progResume').checked?1:0,
  segs:r.segs.slice(0,r.segCount)}}
function progApplyEnabled(){const en=$('progEnabled')&&$('progEnabled').checked;$('progCard').classList.toggle('off',!en);
 document.querySelectorAll('#progCard input,#progCard select,#progCard button').forEach(e=>{e.disabled=!authed||(!en&&e.id!='progEnabled')});
 if($('progEnabled'))$('progEnabled').disabled=!authed}
async function progEnabledChanged(){if(!authed)return msg('请先登录');
 try{progData=await jpost('/api/program',{enabled:$('progEnabled').checked?1:0});
  msg($('progEnabled').checked?'程序段已打开，主页出现程序入口':'程序段已关闭');progApplyEnabled();status()}catch(e){}}
async function progSave(){if(!authed)return msg('请先登录');
 const done=busy('progSaveBtn');try{progData=await jpost('/api/program',progPayload());$('progDirty').textContent='';
  msg('配方已保存');progRender()}catch(e){}finally{done()}}
async function progCmd(cmd){if(!authed)return msg('请先登录');
 if(cmd=='stop'&&!confirm('停止程序？回到手动设定温度。'))return;
 try{const o=$('progDirty').textContent?progPayload():{recipe:progShown};o.cmd=cmd;progData=await jpost('/api/program',o);
  $('progDirty').textContent='';msg('程序指令已发送');status()}catch(e){}}
async function loadParams(force){if(pLoaded&&!force&&$('pDirty').textContent)return;
 try{const o=await jget('/api/params');fill(PDEF,'p',o);fill(SDEF,'s',o);pSnap=collect(PDEF,'p');sSnap=collect(SDEF,'s');loadedTimer=o.timer||'00:00';pLoaded=true;$('pDirty').textContent='';$('sDirty').textContent='';setAuth(authed)}catch(e){}}
async function saveParams(){if(!authed)return msg('请先登录');let o;try{o=collect(PDEF,'p')}catch(e){return msg(e.message)}
 if(o.alarmLo>=o.alarmHi)return msg('报警下限必须小于上限');
 if(loadedTimer&&o.timer===loadedTimer){delete o.timer}
 if(pSnap)Object.keys(o).forEach(k=>{if(k!='timer'&&String(o[k])===String(pSnap[k]))delete o[k]}); // send only changed fields
 const done=busy('saveP');try{await jpost('/api/params',o);$('pDirty').textContent='';msg('参数已保存');status();loadParams(true)}catch(e){}finally{done()}}
async function saveSys(){if(!authed)return msg('请先登录');let o;try{o=collect(SDEF,'s')}catch(e){return msg(e.message)}
 if(sSnap)Object.keys(o).forEach(k=>{if(String(o[k])===String(sSnap[k]))delete o[k]});
 const done=busy('saveSysBtn');try{await jpost('/api/params',o);$('sDirty').textContent='';msg('已保存');loadParams(true)}catch(e){}finally{done()}}
async function toggleRun(){if(!authed)return msg('请先登录');
 if(run&&!confirm('确定停止运行？加热输出将关闭。'))return;
 try{await jpost('/api/params',{run:run?0:1});msg(run?'已停止':'已启动');status()}catch(e){}}
async function loadEng(force){if(!authed)return;if(eLoaded&&!force&&$('eDirty').textContent)return;
 try{fill(EDEF,'e',await jget('/api/eng'));eSnap=collect(EDEF,'e');eLoaded=true;$('eDirty').textContent='';setAuth(true);engAlarmCoilVis()}catch(e){}}
async function saveEng(){if(!authed)return msg('请先登录');let o;try{o=collect(EDEF,'e')}catch(e){return msg(e.message)}
 if(o.spMin>=o.spMax)return msg('设定下限必须小于上限');
 if(eSnap)Object.keys(o).forEach(k=>{if(String(o[k])===String(eSnap[k]))delete o[k]});
 if(!confirm('保存工程参数？采集/IO 配置错误可能导致采不到温度或加热失控。'))return;
 const done=busy('saveEngBtn');try{await jpost('/api/eng',o);$('eDirty').textContent='';msg('工程参数已保存');loadEng(true)}catch(e){}finally{done()}}
async function autoTune(){if(!authed)return msg('请先登录');
 if(!confirm('启动 PID 自整定？设备会主动升降温一段时间。'))return;
 try{await jpost('/api/eng',{autoTune:1});msg('自整定已启动')}catch(e){}}
async function restartDev(){if(!authed)return msg('请先登录');if(!confirm('重启设备？加热输出将短暂关闭。'))return;
 try{await jpost('/api/restart',{});msg('设备重启中，请稍后刷新',6000)}catch(e){}}
async function login(){const b=$('loginBtn');b.disabled=true;
 try{await jpost('/api/login',{password:$('pw').value});$('pw').value='';setAuth(true);msg('登录成功');loadParams(true);loadProgram(true);eLoaded=false;loadEng(true)}
 catch(e){if(e.message!='locked')msg('密码错误')}finally{b.disabled=false}}
$('pw').addEventListener('keydown',e=>{if(e.key=='Enter')login()});
async function logout(){try{await jpost('/api/logout',{})}catch(e){}setAuth(false);msg('已退出登录')}
async function chpw(){if($('pw2').value.length<4)return msg('新密码至少 4 位');
 try{await jpost('/api/password',{password:$('pw2').value});$('pw2').value='';setAuth(false);msg('密码已修改，请用新密码重新登录',5000)}catch(e){}}
async function scan(){const b=$('scanBtn');b.disabled=true;b.textContent='扫描中…';
 try{const r=await jget('/api/wifi/scan');
  const sel=$('ssidSel');sel.innerHTML='';
  if(!r.nets.length){const o=document.createElement('option');o.value='';o.textContent='未扫到网络';sel.appendChild(o)}
  r.nets.forEach(n=>{const o=document.createElement('option');o.value=n.ssid;
   o.textContent=n.ssid+' · '+n.rssi+'dBm'+(n.open?' · 开放':'');sel.appendChild(o)});
  if(r.nets.length)$('ssid').value=r.nets[0].ssid;msg('扫描完成，共 '+r.nets.length+' 个网络')}
 catch(e){msg('扫描失败')}finally{b.disabled=false;b.textContent='扫描'}}
$('ssidSel').onchange=e=>$('ssid').value=e.target.value;
async function saveWifi(){if(!authed)return msg('请先登录');if(!$('ssid').value)return msg('请输入 SSID');
 const done=busy('wifiSaveBtn','连接中…');
 try{await jpost('/api/wifi',{ssid:$('ssid').value,password:$('wpass').value});
 msg('已保存，设备连接中；请在设备设置页查看新 IP',5000)}catch(e){}finally{done()}}
function ota(){if(!authed)return msg('请先登录');const f=$('fw').files[0];if(!f)return msg('先选固件文件');
 if(!confirm('上传并升级固件 '+f.name+'？升级后设备自动重启。'))return;
 const fd=new FormData();fd.append('fw',f);const xhr=new XMLHttpRequest();
 $('otaProg').hidden=false;$('otaBtn').disabled=true;
 xhr.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded/e.total*100);
  $('otaProg').value=p;$('otaText').textContent='上传中 '+p+'%'}};
 xhr.onload=()=>{$('otaBtn').disabled=false;
  $('otaText').textContent=xhr.status==200?'升级完成，设备重启中，请稍后刷新页面':'升级失败（'+xhr.status+'）';
  msg($('otaText').textContent,5000)};
 xhr.onerror=()=>{$('otaBtn').disabled=false;$('otaText').textContent='上传中断，请检查连接后重试'};
 xhr.open('POST','/api/ota');xhr.send(fd)}
(async()=>{const _h=location.hash.slice(1);if(['monitor','params','prog','system','eng'].includes(_h))showTab(_h);await status();curve();loadParams(true);loadProgram(true);
 try{setAuth((await jget('/api/session')).authed)}catch(e){}
 setInterval(status,1000);setInterval(curve,5000)})();
</script></body></html>
)HTML";

static void setupRoutes() {
  const char* hdrs[] = {"Cookie", "Content-Type"};
  server.collectHeaders(hdrs, 2);
  server.on("/", HTTP_GET, []() {
    server.sendHeader("Cache-Control", "no-store");
    server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
  });
  server.on("/api/status", HTTP_GET, apiStatus);
  server.on("/api/history", HTTP_GET, apiHistory);
  server.on("/api/params", HTTP_GET, apiParamsGet);
  server.on("/api/params", HTTP_POST, apiParamsPost);
  server.on("/api/program", HTTP_GET, apiProgramGet);
  server.on("/api/program", HTTP_POST, apiProgramPost);
  server.on("/api/eng", HTTP_GET, apiEngGet);
  server.on("/api/eng", HTTP_POST, apiEngPost);
  server.on("/api/login", HTTP_POST, apiLogin);
  server.on("/api/session", HTTP_GET, apiSession);
  server.on("/api/logout", HTTP_POST, apiLogout);
  server.on("/api/password", HTTP_POST, apiPassword);
  server.on("/api/wifi/scan", HTTP_GET, apiWifiScan);
  server.on("/api/wifi", HTTP_POST, apiWifiSave);
  server.on("/api/ota", HTTP_POST, apiOtaDone, apiOtaUpload);
  server.on("/api/restart", HTTP_POST, []() {
    if (!authed()) return needAuth();
    server.send(200, "application/json", "{\"ok\":true,\"note\":\"rebooting\"}");
    restartReq = true; // baud/parity edits need this; no physical access required
  });
  server.onNotFound([]() {
    String uri = server.uri();
    if (uri.startsWith("/api/")) // API typos must not look like HTML 200
      return server.send(404, "application/json", "{\"ok\":false,\"err\":\"not found\"}");
    String ip = netIpText();
    if (ip == "--") return server.send(404, "text/plain", "");
    server.sendHeader("Location", "http://" + ip + "/", true); // captive portal
    server.send(302, "text/plain", "");
  });
  // r17: server.begin() moved to startRadio() so the WiFi switch can
  // stop/start the Web admin without re-registering routes.
}

static void startRadio(); // defined below netTask
static void stopRadio();
static void netTask(void*) {
  setupRoutes();
  uint32_t lastCheck = 0;
  for (;;) {
    if (!wifiOn) { // r17 master switch off: radio fully down, task idles
      if (netUp) stopRadio();
      delay(50);
      continue;
    }
    if (!netUp) startRadio();
    if (apCancelRequested) { // r17: cancel takes effect immediately
      apCancelRequested = false; apRequested = false; apAutoSuppress = true;
      if (apOn) stopAp();
    }
    if (apRequested && !apOn) startAp(); // r17: immediate, not at the 2 s check
    server.handleClient();
    if (apOn) dns.processNextRequest();
    if (otaReboot || restartReq) { delay(otaReboot ? 2000 : 500); ESP.restart(); } // OTA: keep the 100% dialog visible ~2 s
    uint32_t now = millis();
    if (now - lastCheck >= 2000) {
      lastCheck = now;
      if (apRequested && !apOn) startAp();
      if (wifiTrialUntil && netStaConnected() && WiFi.SSID() == cfgSsid) {
        wifiTrialUntil = 0; saveNetCfg(); // trial succeeded: persist
        Serial.println("net: WiFi trial ok, credentials saved");
      } else if (wifiTrialUntil && (int32_t)(now - wifiTrialUntil) > 0) {
        wifiTrialUntil = 0;
        cfgSsid = prevSsid; cfgPass = prevPass; // roll back
        Serial.println("net: WiFi trial failed, rolled back");
        if (cfgSsid.length()) WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
        apAutoSuppress = false; apRequested = true;
      }
      if (netStaConnected()) {
        staDownSince = 0; apAutoSuppress = false;
        if (!mdnsUp && MDNS.begin("qingju-temp")) { // http://qingju-temp.local/
          MDNS.addService("http", "tcp", 80); mdnsUp = true;
          Serial.println("net: mDNS qingju-temp.local up");
        }
        if (apOn && !apRequested) stopAp();
        if (apRequested && now > 0) { /* keep AP while user provisioning */ }
      } else {
        if (!staDownSince) staDownSince = now;
        // no creds, or STA down 60 s: (re)open provisioning AP
        if (!apOn && !apAutoSuppress && (!cfgSsid.length() || now - staDownSince > 60000)) startAp();
        // r7: outage AP (fixed password) must not stay open forever:
        // 10 min windows, then close and reopen after the 60 s rule
        if (apOn && cfgSsid.length() && !apRequested && now - apOnSince > 600000) {
          stopAp(); staDownSince = now;
        }
        // reconnect attempt every check while creds exist (WiFi stack
        // also auto-reconnects; begin() here covers AP->STA switches)
        static uint32_t lastBegin = 0;
        if (cfgSsid.length() && now - lastBegin > 15000) {
          lastBegin = now;
          WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
        }
      }
      // provisioning AP requested from the panel: auto-close after
      // 10 min if STA is healthy, so it does not linger open
      static uint32_t apReqAt = 0;
      if (apRequested && !apReqAt) apReqAt = now;
      if (!apRequested) apReqAt = 0;
      if (apRequested && apReqAt && now - apReqAt > 600000) {
        apRequested = false;
        if (netStaConnected()) stopAp();
      }
    }
    delay(2);
  }
}

static void startRadio() {
  WiFi.mode(WIFI_AP_STA); // r8: mode first, macAddress before init reads 00
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char name[24];
  snprintf(name, sizeof name, "QingJu-Temp-%02X%02X", mac[4], mac[5]);
  apName = name;
  WiFi.setHostname("qingju-temp");
  WiFi.setTxPower(WIFI_POWER_11dBm); // r9: lower TX current spikes / MSPI load; AP is room-range only
  WiFi.setAutoReconnect(true);
  if (cfgSsid.length()) WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
  else { apAutoSuppress = false; apRequested = true; } // first boot: provisioning hotspot
  staDownSince = millis();
  server.begin();
  netUp = true;
  Serial.printf("net: WiFi init, AP name %s, STA ssid %s\n", apName.c_str(),
                cfgSsid.length() ? cfgSsid.c_str() : "(none)");
}
static void stopRadio() {
  // r17: full wireless shutdown for no-wireless sites -- Web admin,
  // captive DNS, mDNS, AP and STA all stop and the radio powers
  // down (WIFI_OFF). Credentials/admin password stay in NVS.
  apRequested = false;
  wifiTrialUntil = 0;
  dns.stop();
  if (mdnsUp) { MDNS.end(); mdnsUp = false; }
  server.stop();
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true, false); // wifioff, keep stored credentials
  WiFi.mode(WIFI_OFF);
  apOn = false;
  sessionToken = "";
  netUp = false;
  Serial.println("net: WiFi off (master switch)");
}
void netSetEnabled(bool on) {
  P.wifiEnable = on;
  paramsSaveNow(); // persist immediately: a power cut must not resurrect wireless
  wifiOn = on;
  if (on && initCalled && !taskStarted) {
    taskStarted = true;
    xTaskCreatePinnedToCore(netTask, "net", 8192, nullptr, 1, nullptr, 0);
  }
  // If netInit() has not run yet (first 4 s), it will honour wifiOn.
  // Otherwise the net task reconciles within ~50 ms (instant effect).
}
void netInit() {
  loadNetCfg();
  wifiOn = P.wifiEnable;
  initCalled = true;
  if (!wifiOn) {
    Serial.println("net: WiFi disabled by master switch, radio stays off");
    return; // no task, no WiFi.mode(), nothing transmitted
  }
  taskStarted = true;
  xTaskCreatePinnedToCore(netTask, "net", 8192, nullptr, 1, nullptr, 0);
}
