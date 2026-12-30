// Standalone OBD2 / Toyota scanner: ESP32 + SN65HVD230.
// Web UI on the scanner's own Wi-Fi (http://192.168.4.1), a Bluetooth LE link
// for the Android app, and a serial console.
#include <Arduino.h>
#include <WebServer.h>
#include <WiFi.h>

#include <functional>

#include "ble_link.h"
#include "can_bus.h"
#include "config.h"
#include "obd.h"
#include "web_ui.h"

namespace {

// Common Toyota/Lexus diagnostic request IDs (response ID = request + 8).
// Not every car has every module and some models differ; a scan keeps only
// the ones that actually answer.
struct KnownEcu {
  const char* name;
  uint32_t tx;
};
const KnownEcu kCandidates[] = {
    {"Engine (ECM)", 0x7E0},   {"Transmission", 0x7E1},     {"Hybrid control", 0x7E2},
    {"ABS / VSC", 0x7B0},      {"Airbag (SRS)", 0x780},     {"Combination meter", 0x7C0},
    {"Power steering", 0x7A1}, {"Air conditioning", 0x7C4},
};
// Body modules sit behind a gateway: 0x750 -> 0x758 plus an extended address byte.
constexpr uint32_t kBodyGatewayTx = 0x750;
constexpr uint32_t kEngineTx = 0x7E0;

struct FoundEcu {
  char name[28];
  IsoTpAddr addr;
};
FoundEcu g_ecus[48];
int g_ecuCount = 0;
bool g_scanned = false;
uint32_t g_obdRx[8];
int g_obdCount = 0;
uint8_t g_pidMap[32];
bool g_pidMapValid = false;
obd::Dtc g_dtcs[64];
uint8_t g_rawBuf[512];
WebServer g_server(80);

IsoTpAddr makeAddr(uint32_t tx, int ext = -1) {
  IsoTpAddr a;
  a.txId = tx;
  a.rxId = tx + 8;
  a.txExt = ext;
  a.rxExt = ext;
  return a;
}

String addrLabel(const IsoTpAddr& a) {
  char b[16];
  if (a.txExt >= 0)
    snprintf(b, sizeof b, "%03X:%02X", (unsigned)a.txId, (unsigned)a.txExt);
  else
    snprintf(b, sizeof b, "%03X", (unsigned)a.txId);
  return b;
}

String jsonStr(const String& s) {
  String o = "\"";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if ((uint8_t)c < 0x20) {
      o += ' ';
    } else {
      o += c;
    }
  }
  return o + "\"";
}

void addEcu(const char* name, const IsoTpAddr& a) {
  if (g_ecuCount >= (int)(sizeof g_ecus / sizeof g_ecus[0])) return;
  FoundEcu& e = g_ecus[g_ecuCount++];
  snprintf(e.name, sizeof e.name, "%s", name);
  e.addr = a;
}

// ---- Actions shared by the web UI and the serial console -------------------

void scanEcus(bool body) {
  if (!body || !g_scanned) {
    g_ecuCount = 0;
    for (const auto& c : kCandidates)
      if (obd::probe(makeAddr(c.tx))) addEcu(c.name, makeAddr(c.tx));
    g_obdCount = obd::discoverObd(g_obdRx, 8);
    g_scanned = true;
  }
  if (body) {
    int kept = 0;  // drop body modules from an earlier body scan
    for (int i = 0; i < g_ecuCount; i++)
      if (g_ecus[i].addr.txExt < 0) g_ecus[kept++] = g_ecus[i];
    g_ecuCount = kept;
    for (int ext = 0; ext <= 0xFF; ext++) {
      IsoTpAddr a = makeAddr(kBodyGatewayTx, ext);
      if (obd::probe(a, 60)) addEcu(ext == 0x2A ? "Tire pressure (TPMS)" : "Body module", a);
    }
  }
}

using SectionSink =
    std::function<void(const String& title, const String& sub, int n, const obd::Dtc* d)>;

void collectDtcs(const SectionSink& sink) {
  if (!g_scanned) scanEcus(false);
  static const struct {
    uint8_t mode;
    const char* label;
  } kModes[] = {{0x03, "stored"}, {0x07, "pending"}, {0x0A, "permanent"}};

  for (int i = 0; i < g_obdCount; i++) {
    IsoTpAddr a = makeAddr(g_obdRx[i] - 8);
    for (const auto& m : kModes) {
      int n = obd::readObdDtcs(a, m.mode, g_dtcs, 64);
      if (m.mode == 0x0A && n == obd::ERR_NEGATIVE) continue;  // pre-2010 cars lack mode 0A
      char sub[40];
      snprintf(sub, sizeof sub, "ECU %03X, mode %02X", (unsigned)g_obdRx[i], m.mode);
      sink(String("OBD2 ") + m.label + " codes", sub, n, g_dtcs);
    }
  }
  for (int i = 0; i < g_ecuCount; i++) {
    obd::Proto p;
    int n = obd::readEnhancedDtcs(g_ecus[i].addr, g_dtcs, 64, &p);
    sink(String(g_ecus[i].name) + " (enhanced)",
         addrLabel(g_ecus[i].addr) + " \xC2\xB7 " + obd::protoName(p), n, g_dtcs);
  }
}

using ClearSink = std::function<void(const String& name, bool ok, const String& msg)>;

void clearAll(const ClearSink& sink) {
  if (!g_scanned) scanEcus(false);
  int refused = 0;
  int ok = obd::clearObdAll(&refused);
  sink("OBD2 mode 04", ok > 0,
       String(ok) + " ECU(s) cleared" + (refused ? ", " + String(refused) + " refused" : ""));
  for (int i = 0; i < g_ecuCount; i++) {
    bool done = obd::clearEnhanced(g_ecus[i].addr);
    sink(String(g_ecus[i].name) + " " + addrLabel(g_ecus[i].addr), done,
         done ? "cleared" : "refused or no response");
  }
}

void collectLive(const std::function<void(const obd::PidDef&, float)>& sink) {
  IsoTpAddr ecm = makeAddr(kEngineTx);
  if (!g_pidMapValid) g_pidMapValid = obd::readSupportedPids(ecm, g_pidMap);
  if (!g_pidMapValid) return;
  size_t count;
  const obd::PidDef* pids = obd::pidTable(&count);
  for (size_t i = 0; i < count; i++) {
    float v;
    if (obd::pidSupported(g_pidMap, pids[i].pid) && obd::readPid(ecm, pids[i], &v))
      sink(pids[i], v);
  }
}

String formatValue(float v) { return String(v, fabsf(v) >= 100 ? 0 : 1); }

bool parseAddr(String s, uint32_t* id, int* ext) {
  s.trim();
  int colon = s.indexOf(':');
  String idPart = colon >= 0 ? s.substring(0, colon) : s;
  char* end;
  *id = strtoul(idPart.c_str(), &end, 16);
  if (idPart.isEmpty() || *end || *id > 0x7FF) return false;
  *ext = -1;
  if (colon >= 0) {
    String e = s.substring(colon + 1);
    long v = strtol(e.c_str(), &end, 16);
    if (e.isEmpty() || *end || v < 0 || v > 0xFF) return false;
    *ext = (int)v;
  }
  return true;
}

int parseHex(String s, uint8_t* out, int max) {
  s.replace(" ", "");
  if (s.isEmpty() || s.length() % 2) return -1;
  int n = 0;
  for (size_t i = 0; i < s.length(); i += 2) {
    if (n >= max || !isxdigit(s[i]) || !isxdigit(s[i + 1])) return -1;
    out[n++] = (uint8_t)strtoul(s.substring(i, i + 2).c_str(), nullptr, 16);
  }
  return n;
}

String toHex(const uint8_t* d, int n) {
  String o;
  char b[4];
  for (int i = 0; i < n; i++) {
    snprintf(b, sizeof b, i ? " %02X" : "%02X", d[i]);
    o += b;
  }
  return o;
}

// Returns the response as hex, or an error string starting with "Error:".
String rawRequest(uint32_t tx, int ext, const String& hex) {
  uint8_t req[7];
  int len = parseHex(hex, req, ext >= 0 ? 6 : 7);
  if (len < 0) return "Error: data must be 1-7 hex bytes (1-6 with ext)";
  int n = isotpRequest(makeAddr(tx, ext), req, len, g_rawBuf, sizeof g_rawBuf);
  if (n < 0) return String("Error: ") + obd::errorString(n);
  return toHex(g_rawBuf, n);
}

// ---- JSON replies, shared by the web API and Bluetooth ----------------------
// A failed request carries an "error" key; `code` is the HTTP status to use.

struct Reply {
  int code;
  String body;
};

Reply jsonError(const String& msg, int code) { return {code, "{\"error\":" + jsonStr(msg) + "}"}; }

Reply replyScan(bool body) {
  scanEcus(body);
  String j = "{\"ecus\":[";
  for (int i = 0; i < g_ecuCount; i++) {
    if (i) j += ',';
    j += "{\"name\":" + jsonStr(g_ecus[i].name) + ",\"addr\":" + jsonStr(addrLabel(g_ecus[i].addr)) + "}";
  }
  j += "],\"obd\":[";
  for (int i = 0; i < g_obdCount; i++) {
    if (i) j += ',';
    char b[8];
    snprintf(b, sizeof b, "%03X", (unsigned)g_obdRx[i]);
    j += jsonStr(b);
  }
  return {200, j + "]}"};
}

Reply replyDtcs() {
  String j = "{\"sections\":[";
  bool first = true;
  collectDtcs([&](const String& title, const String& sub, int n, const obd::Dtc* d) {
    if (!first) j += ',';
    first = false;
    j += "{\"title\":" + jsonStr(title) + ",\"sub\":" + jsonStr(sub) + ",\"err\":" +
         (n < 0 ? jsonStr(obd::errorString(n)) : String("null")) + ",\"codes\":[";
    for (int i = 0; i < n; i++) {
      if (i) j += ',';
      j += "{\"c\":" + jsonStr(d[i].code) + ",\"n\":" + jsonStr(d[i].note) + "}";
    }
    j += "]}";
  });
  return {200, j + "]}"};
}

Reply replyClear() {
  String j = "{\"results\":[";
  bool first = true;
  clearAll([&](const String& name, bool ok, const String& msg) {
    if (!first) j += ',';
    first = false;
    j += "{\"name\":" + jsonStr(name) + ",\"ok\":" + (ok ? "true" : "false") +
         ",\"msg\":" + jsonStr(msg) + "}";
  });
  g_pidMapValid = false;
  return {200, j + "]}"};
}

// "value" is the display string the web page shows; "pid" and "v" let an app
// pick out a reading (speed is PID 0x0D) and do its own unit conversion.
Reply replyLive() {
  String j = "{\"values\":[";
  bool first = true;
  collectLive([&](const obd::PidDef& p, float v) {
    if (!first) j += ',';
    first = false;
    j += "{\"pid\":" + String(p.pid) + ",\"name\":" + jsonStr(p.name) + ",\"unit\":" +
         jsonStr(p.unit) + ",\"value\":" + jsonStr(formatValue(v)) + ",\"v\":" + String(v, 2) +
         (p.dash ? ",\"dash\":true" : "") + "}";
  });
  return {200, j + "]}"};
}

Reply replyVin() {
  char vin[18];
  if (!obd::readVin(makeAddr(kEngineTx), vin)) return jsonError("no VIN response", 502);
  return {200, "{\"vin\":" + jsonStr(vin) + "}"};
}

Reply replyReadiness() {
  obd::MonitorStatus m;
  if (!obd::readMonitors(makeAddr(kEngineTx), &m)) return jsonError("engine ECU didn't answer mode 01 PID 01", 502);
  String j = String("{\"mil\":") + (m.mil ? "true" : "false") + ",\"dtcCount\":" + String(m.dtcCount) +
             ",\"ignition\":" + jsonStr(m.diesel ? "diesel" : "spark") + ",\"monitors\":[";
  for (int i = 0; i < m.count; i++) {
    if (i) j += ',';
    j += "{\"name\":" + jsonStr(m.monitors[i].name) + ",\"complete\":" + (m.monitors[i].complete ? "true" : "false") + "}";
  }
  return {200, j + "]}"};
}

// Raw reply included so a reading can be checked against a tire gauge.
Reply replyTpms() {
  obd::TireReading t[8];
  uint8_t raw[64];
  int rawLen = 0;
  int n = obd::readToyotaTpms(t, 8, raw, &rawLen);
  if (n < 0) return jsonError(String("no tire pressure reply from 750:2A (") + obd::errorString(n) + ")", 502);
  String j = "{\"source\":\"750:2A 21 30\",\"raw\":" + jsonStr(toHex(raw, rawLen)) + ",\"tires\":[";
  for (int i = 0; i < n; i++) {
    if (i) j += ',';
    j += "{\"raw\":" + String(t[i].raw) + ",\"kpa\":" + String(t[i].kpa, 1) + "}";
  }
  return {200, j + "]}"};
}

// ---- Panels: readings the app shows without knowing what they are -----------
// Each panel: {"id","title","note","error","items":[{"name","value","unit","v","warn"}]}.
// "v" + "unit" let the app convert units it knows; "warn" highlights a row.
// Add a reading here and the app shows it with no app update.

String panelItem(const String& name, const String& value, bool warn = false, const char* unit = nullptr,
                 float v = NAN) {
  String j = "{\"name\":" + jsonStr(name) + ",\"value\":" + jsonStr(value);
  if (unit) j += ",\"unit\":" + jsonStr(unit);
  if (!isnan(v)) j += ",\"v\":" + String(v, 2);
  if (warn) j += ",\"warn\":true";
  return j + "}";
}

String panel(const char* id, const char* title, const String& note, const String& error, const String& items) {
  return String("{\"id\":") + jsonStr(id) + ",\"title\":" + jsonStr(title) + ",\"note\":" + jsonStr(note) +
         ",\"error\":" + (error.length() ? jsonStr(error) : String("null")) + ",\"items\":[" + items + "]}";
}

String readinessPanel() {
  obd::MonitorStatus m;
  if (!obd::readMonitors(makeAddr(kEngineTx), &m))
    return panel("readiness", "Emissions readiness", "", "engine ECU didn't answer mode 01 PID 01", "");
  String items = panelItem("Check-engine light", m.mil ? "ON" : "off", m.mil);
  items += "," + panelItem("Stored codes", String(m.dtcCount), m.dtcCount > 0);
  items += "," + panelItem("Engine type", m.diesel ? "diesel" : "spark ignition");
  for (int i = 0; i < m.count; i++)
    items += "," + panelItem(m.monitors[i].name, m.monitors[i].complete ? "ready" : "not ready", !m.monitors[i].complete);
  return panel("readiness", "Emissions readiness",
               "\"Not ready\" monitors haven't finished their self-test since codes were cleared or the "
               "battery was disconnected; an inspection may fail until they are ready.",
               "", items);
}

String tpmsPanel() {
  obd::TireReading t[8];
  uint8_t raw[64];
  int rawLen = 0;
  int n = obd::readToyotaTpms(t, 8, raw, &rawLen);
  if (n < 0)
    return panel("tpms", "Tire pressure", "Not every Toyota keeps its TPMS module at 750:2A.",
                 String("no reply from the TPMS module (") + obd::errorString(n) + ")", "");
  float top = 0;
  for (int i = 0; i < n; i++) top = t[i].kpa > top ? t[i].kpa : top;
  String items;
  for (int i = 0; i < n; i++) {
    if (i) items += ',';
    // Flag a tire well below the fullest one: a slow leak shows up as a gap.
    items += panelItem("Tire " + String(i + 1), String(t[i].kpa, 0), t[i].kpa < top * 0.9f, "kPa", t[i].kpa);
  }
  return panel("tpms", "Tire pressure",
               "From the Toyota TPMS module (750:2A, 21 30). Wheel positions aren't confirmed: check one tire "
               "with a gauge. Raw reply: " + toHex(raw, rawLen),
               "", items);
}

Reply replyPanels() { return {200, "{\"panels\":[" + tpmsPanel() + "," + readinessPanel() + "]}"}; }

Reply replyStatus() {
  char s[128];
  canbus::statusString(s, sizeof s);
  return {200, "{\"can\":" + jsonStr(s) + "}"};
}

// ---- Web API ----------------------------------------------------------------

void sendJson(const String& body, int code = 200) {
  g_server.send(code, "application/json; charset=utf-8", body);
}

void sendReply(const Reply& r) { sendJson(r.body, r.code); }

void handleScan() { sendReply(replyScan(g_server.hasArg("body"))); }
void handleDtcs() { sendReply(replyDtcs()); }
void handleClear() { sendReply(replyClear()); }
void handleLive() { sendReply(replyLive()); }
void handleVin() { sendReply(replyVin()); }
void handleStatus() { sendReply(replyStatus()); }
void handleReadiness() { sendReply(replyReadiness()); }
void handlePanels() { sendReply(replyPanels()); }
void handleTpms() { sendReply(replyTpms()); }

void handleRaw() {
  uint32_t tx;
  int ext;
  String addr = g_server.arg("tx");
  if (g_server.arg("ext").length()) addr += ":" + g_server.arg("ext");
  if (!parseAddr(addr, &tx, &ext)) return sendJson("{\"error\":\"bad tx / ext\"}", 400);
  String r = rawRequest(tx, ext, g_server.arg("data"));
  if (r.startsWith("Error: ")) return sendJson("{\"error\":" + jsonStr(r.substring(7)) + "}");
  sendJson("{\"hex\":" + jsonStr(r) + "}");
}

// ---- Bluetooth --------------------------------------------------------------
// The app writes "<id> <command>" and gets back {"id":<id>,"data":<reply>}.
// Raw requests are left out on purpose: they can send any diagnostic service.

Reply bleDispatch(const String& cmd) {
  if (cmd == "scan") return replyScan(false);
  if (cmd == "scanbody") return replyScan(true);
  if (cmd == "dtcs") return replyDtcs();
  if (cmd == "clear") return replyClear();
  if (cmd == "live") return replyLive();
  if (cmd == "vin") return replyVin();
  if (cmd == "status") return replyStatus();
  if (cmd == "readiness") return replyReadiness();
  if (cmd == "tpms") return replyTpms();
  if (cmd == "panels") return replyPanels();
  return jsonError("unknown command: " + cmd, 400);
}

void pollBle() {
  String line;
  if (!ble::takeRequest(&line)) return;
  line.trim();
  int sp = line.indexOf(' ');
  long id = sp > 0 ? line.substring(0, sp).toInt() : 0;
  String cmd = sp > 0 ? line.substring(sp + 1) : line;
  cmd.trim();
  Serial.printf("ble> %s\n", line.c_str());
  ble::sendResponse("{\"id\":" + String(id) + ",\"data\":" + bleDispatch(cmd).body + "}");
}

// ---- Serial console ---------------------------------------------------------

void printHelp() {
  Serial.println(
      "Commands:\n"
      "  scan                 probe common Toyota modules + OBD2 responders\n"
      "  scanbody             probe body modules behind the 0x750 gateway (~20 s)\n"
      "  dtc                  read all trouble codes\n"
      "  clear                clear all trouble codes (engine off, ignition on)\n"
      "  live                 one snapshot of live data\n"
      "  vin                  read VIN\n"
      "  readiness            check-engine light and emissions readiness monitors\n"
      "  tpms                 Toyota tire pressures (TPMS module 750:2A)\n"
      "  raw <tx[:ext]> <hex> send a request, e.g. 'raw 7E0 0902' or 'raw 750:40 3E00'\n"
      "  status               CAN controller state\n"
      "  selftest             check the transceiver wiring (bench use)\n"
      "  listen [secs]        bench: does this board hear other nodes on the bus?\n"
      "  ping [secs]          bench: send one frame (7F0), does another node acknowledge it?");
}

void runCommand(String line) {
  line.trim();
  if (line.isEmpty()) return;
  if (line == "help" || line == "?") {
    printHelp();
  } else if (line == "scan" || line == "scanbody") {
    scanEcus(line == "scanbody");
    Serial.printf("%d module(s):\n", g_ecuCount);
    for (int i = 0; i < g_ecuCount; i++)
      Serial.printf("  %-7s %s\n", addrLabel(g_ecus[i].addr).c_str(), g_ecus[i].name);
    for (int i = 0; i < g_obdCount; i++) Serial.printf("  OBD2 responder %03X\n", (unsigned)g_obdRx[i]);
  } else if (line == "dtc") {
    collectDtcs([](const String& title, const String& sub, int n, const obd::Dtc* d) {
      Serial.printf("%s [%s]\n", title.c_str(), sub.c_str());
      if (n < 0) Serial.printf("  (%s)\n", obd::errorString(n));
      if (n == 0) Serial.println("  no codes");
      for (int i = 0; i < n; i++) Serial.printf("  %-9s %s\n", d[i].code, d[i].note);
    });
  } else if (line == "clear") {
    clearAll([](const String& name, bool ok, const String& msg) {
      Serial.printf("  %s %s: %s\n", ok ? "OK  " : "FAIL", name.c_str(), msg.c_str());
    });
    g_pidMapValid = false;
  } else if (line == "live") {
    bool any = false;
    collectLive([&](const obd::PidDef& p, float v) {
      any = true;
      Serial.printf("  %-20s %8s %s\n", p.name, formatValue(v).c_str(), p.unit);
    });
    if (!any) Serial.println("  no live data (engine ECU not answering?)");
  } else if (line == "vin") {
    char vin[18];
    Serial.println(obd::readVin(makeAddr(kEngineTx), vin) ? vin : "no VIN response");
  } else if (line == "readiness") {
    obd::MonitorStatus m;
    if (!obd::readMonitors(makeAddr(kEngineTx), &m)) {
      Serial.println("no reply to mode 01 PID 01");
      return;
    }
    Serial.printf("MIL %s, %u stored code(s), %s engine\n", m.mil ? "ON" : "off", m.dtcCount, m.diesel ? "diesel" : "spark");
    for (int i = 0; i < m.count; i++)
      Serial.printf("  %-18s %s\n", m.monitors[i].name, m.monitors[i].complete ? "complete" : "NOT complete");
  } else if (line == "tpms") {
    obd::TireReading t[8];
    uint8_t raw[64];
    int rawLen = 0;
    int n = obd::readToyotaTpms(t, 8, raw, &rawLen);
    if (n < 0) {
      Serial.printf("no tire pressure reply from 750:2A (%s)\n", obd::errorString(n));
      return;
    }
    Serial.printf("raw: %s\n", toHex(raw, rawLen).c_str());
    for (int i = 0; i < n; i++)
      Serial.printf("  tire %d: %5.1f kPa  %4.1f psi  (raw %u)\n", i + 1, t[i].kpa, t[i].kpa * 0.145038f, t[i].raw);
  } else if (line.startsWith("raw ")) {
    String rest = line.substring(4);
    rest.trim();
    int sp = rest.indexOf(' ');
    uint32_t tx;
    int ext;
    if (sp < 0 || !parseAddr(rest.substring(0, sp), &tx, &ext)) {
      Serial.println("usage: raw <tx[:ext]> <hex>");
      return;
    }
    Serial.println(rawRequest(tx, ext, rest.substring(sp + 1)));
  } else if (line == "status") {
    char s[128];
    canbus::statusString(s, sizeof s);
    Serial.println(s);
  } else if (line.startsWith("txlow")) {
    long secs = line.substring(5).toInt();
    if (secs <= 0 || secs > 120) secs = 30;
    Serial.printf("Holding GPIO%d (TX) low for %ld s. Measure CTX, CANH and CANL now.\n", CAN_TX_PIN, secs);
    Serial.flush();  // finish sending before the CAN driver is torn down
    canbus::holdTxLow((uint32_t)secs * 1000);
    Serial.println("TX released, CAN restarted");
  } else if (line == "pinfind") {
    Serial.flush();
    char s[600];
    canbus::findPins(s, sizeof s);
    Serial.println(s);
  } else if (line == "selftest") {
    char s[320];
    canbus::selfTest(s, sizeof s);
    Serial.println(s);
  } else if (line.startsWith("listen")) {
    long secs = line.substring(6).toInt();
    if (secs <= 0 || secs > 30) secs = 3;
    Serial.flush();
    char s[200];
    canbus::listenRx((uint32_t)secs * 1000, s, sizeof s);
    Serial.println(s);
  } else if (line.startsWith("ping")) {
    long secs = line.substring(4).toInt();
    if (secs <= 0 || secs > 30) secs = 1;
    char s[200];
    canbus::pingTest(0x7F0, (uint32_t)secs * 1000, s, sizeof s);
    Serial.println(s);
  } else {
    Serial.println("unknown command, type 'help'");
  }
}

void pollSerial() {
  static String buf;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      Serial.printf("> %s\n", buf.c_str());
      runCommand(buf);
      buf = "";
    } else if (buf.length() < 120) {
      buf += c;
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(200);
  Serial.println("\nOBD scanner starting");

  if (!canbus::begin(CAN_TX_PIN, CAN_RX_PIN)) Serial.println("CAN driver failed to start!");

  WiFi.mode(WIFI_AP);
  WiFi.softAP(WIFI_SSID, WIFI_PASS);
  Serial.printf("Wi-Fi '%s' up, open http://%s\n", WIFI_SSID, WiFi.softAPIP().toString().c_str());

  g_server.on("/", HTTP_GET, [] { g_server.send_P(200, "text/html; charset=utf-8", kIndexHtml); });
  g_server.on("/api/scan", HTTP_GET, handleScan);
  g_server.on("/api/dtcs", HTTP_GET, handleDtcs);
  g_server.on("/api/clear", HTTP_POST, handleClear);
  g_server.on("/api/live", HTTP_GET, handleLive);
  g_server.on("/api/vin", HTTP_GET, handleVin);
  g_server.on("/api/raw", HTTP_GET, handleRaw);
  g_server.on("/api/status", HTTP_GET, handleStatus);
  g_server.on("/api/readiness", HTTP_GET, handleReadiness);
  g_server.on("/api/tpms", HTTP_GET, handleTpms);
  g_server.on("/api/panels", HTTP_GET, handlePanels);
  g_server.begin();

  ble::begin(BLE_NAME, BLE_PASSKEY);
  Serial.printf("Bluetooth '%s' advertising, pairing PIN %06lu\n", BLE_NAME, (unsigned long)BLE_PASSKEY);

  printHelp();
}

void loop() {
  g_server.handleClient();
  pollSerial();
  pollBle();
  canbus::service();
}
