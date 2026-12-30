// Fake Toyota for the bench rig (schematic sheet 2, ESP32 #2).
// Answers the scanner like a car: engine, hybrid, ABS, airbag, and body and
// tire pressure modules behind the 0x750 gateway. The serial console (115200 baud) changes
// trouble codes and live data while the scanner is connected.
//
// Build and flash: pio run -e fake_ecu -t upload
#include <Arduino.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "../can_bus.h"
#include "vehicle_sim.h"

namespace {

// Same wiring as the scanner: GPIO21 -> transceiver CTX, GPIO22 <- CRX.
constexpr int kCanTxPin = 21;
constexpr int kCanRxPin = 22;
constexpr uint32_t kSerialBaud = 115200;
constexpr uint32_t kAnimateEveryMs = 100;

bool g_animate = true;
bool g_log = false;
uint32_t g_lastAnimate = 0;

bool sendToBus(const CanFrame& f) { return canbus::send(f); }
void printLine(const char* s) { Serial.println(s); }

const char* statusText(uint8_t st) {
  if ((st & sim::ST_ACTIVE) && (st & sim::ST_CONFIRMED)) return "active";
  if (st & sim::ST_CONFIRMED) return "confirmed";
  if (st & sim::ST_PENDING) return "pending";
  if (st & sim::ST_SINCE_CLEAR) return "history";
  return "not a fault (scanner hides it)";
}

bool parseStatus(const char* s, uint8_t* st) {
  if (!s || !strcmp(s, "confirmed")) *st = sim::ST_CONFIRMED | sim::ST_SINCE_CLEAR;
  else if (!strcmp(s, "active")) *st = sim::ST_ACTIVE | sim::ST_CONFIRMED | sim::ST_SINCE_CLEAR;
  else if (!strcmp(s, "pending")) *st = sim::ST_PENDING | sim::ST_SINCE_CLEAR;
  else if (!strcmp(s, "history")) *st = sim::ST_SINCE_CLEAR;
  else {
    char* end;
    const long v = strtol(s, &end, 16);
    if (!*s || *end || v < 0 || v > 0xFF) return false;
    *st = (uint8_t)v;
  }
  return true;
}

void printHelp() {
  Serial.println(
      "Fake Toyota ECU. Commands:\n"
      "  list                       modules and their trouble codes\n"
      "  live                       current live-data values\n"
      "  add <ecu> <code> [status]  add a code; status: confirmed (default), active,\n"
      "                             pending, history, or a hex UDS status byte\n"
      "                             e.g. 'add ecm P0420', 'add ecm P0171 pending'\n"
      "  del <ecu> <code>           remove a code\n"
      "  clear [ecu]                remove the codes of one module, or all\n"
      "  ecu <ecu> on|off           plug / unplug a module\n"
      "  slow <ecu> <ms>            answer code reads with 'response pending' first,\n"
      "                             the real reply <ms> later (0 = off, >5000 = scanner times out)\n"
      "  set <name> <number>        rpm, speed, coolant, load, throttle, iat, maf (stops anim)\n"
      "  anim on|off                vary rpm and speed along a 40 s drive cycle\n"
      "  vin <17 characters>        change the VIN\n"
      "  log on|off                 print every request and reply\n"
      "  reset                      restore the default car\n"
      "  status                     CAN controller state and request counts\n"
      "  selftest                   check the transceiver wiring\n"
      "  listen [secs]              bench: does this board hear other nodes on the bus?\n"
      "  ping [secs]                bench: send one frame (7F0), does another node acknowledge it?\n"
      "Modules: ecm, hv, abs, srs, body, tpms");
}

void printList() {
  for (int i = 0; i < sim::ecuCount(); i++) {
    const sim::Ecu& e = sim::ecuAt(i);
    char addr[12];
    if (e.ext >= 0)
      snprintf(addr, sizeof addr, "%03X:%02X", (unsigned)e.reqId, (unsigned)e.ext);
    else
      snprintf(addr, sizeof addr, "%03X", (unsigned)e.reqId);
    Serial.printf("%-5s %-7s %-22s %s%s", e.key, addr, e.name,
                  e.proto == sim::Proto::Uds ? "UDS" : "KWP2000",
                  e.obd != sim::Obd::None ? " + OBD2" : "");
    if (!e.enabled) Serial.print("  [unplugged]");
    if (e.refuseClear) Serial.print("  refuses clear");
    if (e.pendingMs) Serial.printf("  slow %u ms", (unsigned)e.pendingMs);
    Serial.println();
    if (!e.dtcCount) Serial.println("      no codes");
    for (int k = 0; k < e.dtcCount; k++) {
      char code[10];
      sim::formatDtc(e.dtcs[k], code);
      Serial.printf("      %-9s %s (status %02X)\n", code, statusText(e.dtcs[k].status),
                    e.dtcs[k].status);
    }
  }
  Serial.printf("VIN %s\n", sim::vin());
}

struct Field {
  const char* name;
  float sim::Live::*member;
  const char* unit;
};
const Field kFields[] = {
    {"rpm", &sim::Live::rpm, "rpm"},           {"speed", &sim::Live::speed, "km/h"},
    {"coolant", &sim::Live::coolant, "C"},     {"load", &sim::Live::load, "%"},
    {"throttle", &sim::Live::throttle, "%"},   {"iat", &sim::Live::iat, "C"},
    {"maf", &sim::Live::maf, "g/s"},
};

void printLive() {
  sim::Live& L = sim::live();
  for (const Field& f : kFields) Serial.printf("  %-9s %8.1f %s\n", f.name, L.*f.member, f.unit);
  Serial.printf("  animation %s\n", g_animate ? "on" : "off");
}

sim::Ecu* ecuArg(const char* key) {
  sim::Ecu* e = key ? sim::findEcu(key) : nullptr;
  if (!e) Serial.println("unknown module; use ecm, hv, abs, srs, body or tpms");
  return e;
}

bool onOffArg(const char* s, bool* out) {
  if (s && !strcmp(s, "on")) *out = true;
  else if (s && !strcmp(s, "off")) *out = false;
  else {
    Serial.println("expected on or off");
    return false;
  }
  return true;
}

void runCommand(char* line) {
  char* argv[5] = {};
  int argc = 0;
  for (char* t = strtok(line, " \t"); t && argc < 5; t = strtok(nullptr, " \t")) {
    for (char* c = t; *c; c++) *c = (char)tolower((unsigned char)*c);
    argv[argc++] = t;
  }
  if (!argc) return;
  const char* cmd = argv[0];

  if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
    printHelp();
  } else if (!strcmp(cmd, "list")) {
    printList();
  } else if (!strcmp(cmd, "live")) {
    printLive();
  } else if (!strcmp(cmd, "add") || !strcmp(cmd, "del")) {
    if (argc < 3) return (void)Serial.printf("usage: %s <ecu> <code>\n", cmd);
    sim::Ecu* e = ecuArg(argv[1]);
    if (!e) return;
    sim::Dtc d;
    if (!sim::parseDtc(argv[2], &d)) return (void)Serial.println("bad code; expected e.g. P0301 or U0100-87");
    if (!strcmp(cmd, "del")) return (void)Serial.println(sim::removeDtc(*e, d) ? "removed" : "no such code");
    if (!parseStatus(argc > 3 ? argv[3] : nullptr, &d.status))
      return (void)Serial.println("bad status; use confirmed, active, pending, history or hex");
    Serial.println(sim::addDtc(*e, d) ? "added" : "code list full");
  } else if (!strcmp(cmd, "clear")) {
    if (argc > 1) {
      sim::Ecu* e = ecuArg(argv[1]);
      if (!e) return;
      sim::clearDtcs(*e);
    } else {
      for (int i = 0; i < sim::ecuCount(); i++) sim::clearDtcs(sim::ecuAt(i));
    }
    Serial.println("codes removed");
  } else if (!strcmp(cmd, "ecu")) {
    sim::Ecu* e = ecuArg(argc > 1 ? argv[1] : nullptr);
    bool on;
    if (!e || !onOffArg(argc > 2 ? argv[2] : nullptr, &on)) return;
    e->enabled = on;
    Serial.printf("%s %s\n", e->name, on ? "plugged in" : "unplugged");
  } else if (!strcmp(cmd, "slow")) {
    sim::Ecu* e = ecuArg(argc > 1 ? argv[1] : nullptr);
    if (!e) return;
    if (argc < 3) return (void)Serial.println("usage: slow <ecu> <ms>");
    const unsigned long ms = strtoul(argv[2], nullptr, 10);
    e->pendingMs = (uint16_t)(ms > 10000 ? 10000 : ms);
    Serial.printf("%s: response pending %u ms\n", e->name, (unsigned)e->pendingMs);
  } else if (!strcmp(cmd, "set")) {
    if (argc < 3) return (void)Serial.println("usage: set <name> <number>");
    for (const Field& f : kFields) {
      if (strcmp(f.name, argv[1])) continue;
      sim::live().*f.member = strtof(argv[2], nullptr);
      if (g_animate) Serial.println("animation off");
      g_animate = false;
      printLive();
      return;
    }
    Serial.println("unknown value; use rpm, speed, coolant, load, throttle, iat or maf");
  } else if (!strcmp(cmd, "anim")) {
    if (onOffArg(argc > 1 ? argv[1] : nullptr, &g_animate))
      Serial.printf("animation %s\n", g_animate ? "on" : "off");
  } else if (!strcmp(cmd, "vin")) {
    if (argc < 2 || !sim::setVin(argv[1])) return (void)Serial.println("usage: vin <17 characters>");
    Serial.printf("VIN %s\n", sim::vin());
  } else if (!strcmp(cmd, "log")) {
    if (!onOffArg(argc > 1 ? argv[1] : nullptr, &g_log)) return;
    sim::setLog(g_log ? printLine : nullptr);
    Serial.printf("logging %s\n", g_log ? "on" : "off");
  } else if (!strcmp(cmd, "reset")) {
    sim::reset();
    g_animate = true;
    Serial.println("default car restored");
  } else if (!strcmp(cmd, "status")) {
    char s[128];
    canbus::statusString(s, sizeof s);
    Serial.printf("CAN: %s\n", s);
    for (int i = 0; i < sim::ecuCount(); i++)
      Serial.printf("  %-5s %lu request(s)\n", sim::ecuAt(i).key, (unsigned long)sim::ecuAt(i).requests);
  } else if (!strcmp(cmd, "pinfind")) {
    Serial.flush();
    char s[600];
    canbus::findPins(s, sizeof s);
    Serial.println(s);
  } else if (!strcmp(cmd, "selftest")) {
    char s[320];
    canbus::selfTest(s, sizeof s);
    Serial.println(s);
  } else if (!strcmp(cmd, "listen") || !strcmp(cmd, "ping")) {
    long secs = argc > 1 ? strtol(argv[1], nullptr, 10) : 0;
    const bool listen = !strcmp(cmd, "listen");
    if (secs <= 0 || secs > 30) secs = listen ? 3 : 1;
    Serial.flush();
    char s[200];
    if (listen)
      canbus::listenRx((uint32_t)secs * 1000, s, sizeof s);
    else
      canbus::pingTest(0x7F0, (uint32_t)secs * 1000, s, sizeof s);
    Serial.println(s);
  } else {
    Serial.println("unknown command, type 'help'");
  }
}

void pollSerial() {
  static char buf[128];
  static size_t len = 0;
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      buf[len] = '\0';
      Serial.printf("> %s\n", buf);
      runCommand(buf);
      len = 0;
    } else if (len < sizeof buf - 1) {
      buf[len++] = c;
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(kSerialBaud);
  delay(200);
  Serial.println("\nFake Toyota ECU starting");
  sim::begin(sendToBus);
  sim::reset();
  if (!canbus::begin(kCanTxPin, kCanRxPin)) Serial.println("CAN driver failed to start!");
  printHelp();
  printList();
}

void loop() {
  CanFrame f;
  // Short wait keeps replies within a few ms; then take everything queued.
  if (canbus::receive(f, 2)) {
    do {
      sim::onFrame(f, millis());
    } while (canbus::receive(f, 0));
  }
  const uint32_t now = millis();
  sim::poll(now);
  if (g_animate && now - g_lastAnimate >= kAnimateEveryMs) {
    g_lastAnimate = now;
    sim::animate(now);
  }
  pollSerial();
  canbus::service();
}
