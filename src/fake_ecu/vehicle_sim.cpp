#include "vehicle_sim.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace sim {
namespace {

constexpr uint32_t kFunctionalId = 0x7DF;
constexpr uint32_t kFlowControlTimeoutMs = 1000;  // N_Bs: drop the reply if the tester goes quiet
constexpr size_t kMaxReply = 160;
constexpr int kEcuCount = 6;
constexpr uint8_t kPad = 0x00;

// Negative response codes
constexpr uint8_t kServiceNotSupported = 0x11;
constexpr uint8_t kSubFunctionNotSupported = 0x12;
constexpr uint8_t kBadLength = 0x13;
constexpr uint8_t kConditionsNotCorrect = 0x22;
constexpr uint8_t kOutOfRange = 0x31;
constexpr uint8_t kResponsePending = 0x78;

const char kDefaultVin[] = "JTDKN3DU5A0123456";
const char kEcuName[20] = "ECM\0-EngineControl";  // mode 09 PID 0A format, zero padded

// OBD2 mode 01 PIDs the engine ECU supports (the 0x20 range PID is implied).
const uint8_t kEnginePids[] = {0x01, 0x03, 0x04, 0x05, 0x06, 0x07, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
                               0x11, 0x13, 0x15, 0x1C, 0x1F, 0x21, 0x2F, 0x30, 0x31, 0x33, 0x3C,
                               0x42, 0x43, 0x45, 0x46, 0x49, 0x4D, 0x4E, 0x5B, 0x5C, 0x5E};
const uint8_t kMinimalPids[] = {0x01};

enum class Tx : uint8_t { Idle, Delayed, WaitFc, SendCf };

// ISO-TP transmit state, one per ECU.
struct Link {
  Tx state;
  uint8_t buf[kMaxReply];
  uint16_t len, pos;
  uint8_t seq, blockSize, blockLeft, stmin;
  uint32_t due;  // Delayed: send time; WaitFc: give-up time; SendCf: next frame
};

Ecu g_ecus[kEcuCount];
Link g_links[kEcuCount];
Live g_live;
char g_vin[18];
SendFn g_send = nullptr;
LogFn g_log = nullptr;

bool reached(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

// ---- Logging ----------------------------------------------------------------

void logBytes(const Ecu& e, const char* dir, const uint8_t* b, size_t n, const char* note) {
  if (!g_log) return;
  char line[160];
  size_t k = (size_t)snprintf(line, sizeof line, "[%-4s] %s", e.key, dir);
  const size_t shown = n < 24 ? n : 24;
  for (size_t i = 0; i < shown; i++) k += (size_t)snprintf(line + k, sizeof line - k, " %02X", b[i]);
  if (shown < n) k += (size_t)snprintf(line + k, sizeof line - k, " ... (%u bytes)", (unsigned)n);
  snprintf(line + k, sizeof line - k, "%s", note);
  g_log(line);
}

void logText(const Ecu& e, const char* text) {
  if (!g_log) return;
  char line[120];
  snprintf(line, sizeof line, "[%-4s] %s", e.key, text);
  g_log(line);
}

// ---- ISO-TP, ECU side -----------------------------------------------------------

size_t payloadPerFrame(const Ecu& e) { return e.ext >= 0 ? 6 : 7; }

void sendFrame(const Ecu& e, const uint8_t* bytes, size_t n) {
  CanFrame f;
  f.id = e.reqId + 8;
  f.len = 8;
  memset(f.data, kPad, sizeof f.data);
  size_t off = 0;
  if (e.ext >= 0) f.data[off++] = (uint8_t)e.ext;
  memcpy(f.data + off, bytes, n);
  if (g_send) g_send(f);
}

uint32_t stminMs(uint8_t v) {
  if (v <= 0x7F) return v;
  if (v >= 0xF1 && v <= 0xF9) return 1;  // 100-900 us: round up to 1 ms
  return 0x7F;                            // reserved values: use the maximum
}

// Sends the reply in L.buf: a single frame, or a first frame and then waits
// for the tester's flow control.
void startReply(int i, uint32_t now) {
  const Ecu& e = g_ecus[i];
  Link& L = g_links[i];
  logBytes(e, "->", L.buf, L.len, "");
  const size_t cap = payloadPerFrame(e);
  uint8_t fr[8];
  if (L.len <= cap) {
    fr[0] = (uint8_t)L.len;
    memcpy(fr + 1, L.buf, L.len);
    sendFrame(e, fr, L.len + 1);
    L.state = Tx::Idle;
    return;
  }
  fr[0] = (uint8_t)(0x10 | (L.len >> 8));
  fr[1] = (uint8_t)L.len;
  memcpy(fr + 2, L.buf, cap - 1);
  sendFrame(e, fr, cap + 1);
  L.pos = (uint16_t)(cap - 1);
  L.seq = 1;
  L.state = Tx::WaitFc;
  L.due = now + kFlowControlTimeoutMs;
}

// Sends consecutive frames that are due, honouring block size and STmin.
void sendConsecutive(int i, uint32_t now) {
  const Ecu& e = g_ecus[i];
  Link& L = g_links[i];
  const size_t cap = payloadPerFrame(e);
  while (L.state == Tx::SendCf && reached(now, L.due)) {
    uint8_t fr[8];
    size_t n = L.len - L.pos;
    if (n > cap) n = cap;
    fr[0] = (uint8_t)(0x20 | L.seq);
    memcpy(fr + 1, L.buf + L.pos, n);
    sendFrame(e, fr, n + 1);
    L.pos = (uint16_t)(L.pos + n);
    L.seq = (L.seq + 1) & 0x0F;
    if (L.pos >= L.len) {
      L.state = Tx::Idle;
      return;
    }
    if (L.blockSize && --L.blockLeft == 0) {  // block done: wait for the next flow control
      L.state = Tx::WaitFc;
      L.due = now + kFlowControlTimeoutMs;
      return;
    }
    L.due = now + stminMs(L.stmin);
  }
}

void flowControl(int i, const uint8_t* d, uint32_t now) {
  Link& L = g_links[i];
  if (L.state != Tx::WaitFc) return;
  switch (d[0] & 0x0F) {
    case 0:  // continue to send
      L.blockSize = d[1];
      L.blockLeft = d[1];
      L.stmin = d[2];
      L.state = Tx::SendCf;
      L.due = now;
      sendConsecutive(i, now);
      break;
    case 1:  // wait
      L.due = now + kFlowControlTimeoutMs;
      break;
    default:  // overflow or abort
      L.state = Tx::Idle;
      logText(g_ecus[i], "tester aborted the reply (flow control overflow)");
      break;
  }
}

// ---- Services -------------------------------------------------------------------

struct Out {
  uint8_t* p;
  size_t n;
  void put(uint8_t b) {
    if (n < kMaxReply) p[n++] = b;
  }
  void put16(uint32_t v) {
    put((uint8_t)(v >> 8));
    put((uint8_t)v);
  }
  void putBytes(const char* s, size_t len) {
    for (size_t i = 0; i < len; i++) put((uint8_t)s[i]);
  }
};

size_t negative(Out& o, uint8_t sid, uint8_t nrc) {
  o.n = 0;
  o.put(0x7F);
  o.put(sid);
  o.put(nrc);
  return o.n;
}

bool isFault(uint8_t st) {
  return st & (ST_ACTIVE | ST_PENDING | ST_CONFIRMED | ST_SINCE_CLEAR);
}

uint8_t u8(float v) {
  if (!(v > 0.0f)) return 0;
  if (v >= 255.0f) return 255;
  return (uint8_t)(v + 0.5f);
}

uint16_t u16(float v) {
  if (!(v > 0.0f)) return 0;
  if (v >= 65535.0f) return 65535;
  return (uint16_t)(v + 0.5f);
}

const uint8_t* pidList(Obd o, size_t* n) {
  if (o == Obd::Engine) {
    *n = sizeof kEnginePids;
    return kEnginePids;
  }
  if (o == Obd::Minimal) {
    *n = sizeof kMinimalPids;
    return kMinimalPids;
  }
  *n = 0;
  return nullptr;
}

bool pidSupported(Obd o, uint8_t pid) {
  size_t n;
  const uint8_t* list = pidList(o, &n);
  if (pid % 0x20 == 0) {  // "PIDs supported" ranges exist while higher PIDs do
    if (pid == 0) return n > 0;
    for (size_t i = 0; i < n; i++)
      if (list[i] > pid) return true;
    return false;
  }
  for (size_t i = 0; i < n; i++)
    if (list[i] == pid) return true;
  return false;
}

void putSupportBitmap(Out& o, Obd ob, uint8_t base) {
  uint8_t bm[4] = {0, 0, 0, 0};
  for (int k = 1; k <= 0x20; k++) {
    const int pid = base + k;
    if (pid <= 0xFF && pidSupported(ob, (uint8_t)pid)) bm[(k - 1) / 8] |= (uint8_t)(0x80 >> ((k - 1) % 8));
  }
  for (uint8_t b : bm) o.put(b);
}

uint8_t confirmedCount(const Ecu& e) {
  uint8_t c = 0;
  for (int i = 0; i < e.dtcCount; i++)
    if (e.dtcs[i].status & ST_CONFIRMED) c++;
  return c;
}

void putPid(Out& o, const Ecu& e, uint8_t pid, uint32_t now) {
  const Live& L = g_live;
  switch (pid) {
    case 0x01: {  // monitor status since codes cleared
      if (e.obd != Obd::Engine) {
        for (int i = 0; i < 4; i++) o.put(0);
        break;
      }
      const uint8_t c = confirmedCount(e);
      o.put((uint8_t)((c ? 0x80 : 0x00) | (c & 0x7F)));  // MIL + number of codes
      o.put(0x07);                                        // misfire, fuel, component monitors
      o.put(0x65);                                        // catalyst, EVAP, O2 sensor, O2 heater...
      o.put(L.monitorsIncomplete ? 0x65 : 0x00);          // ...not yet complete after a clear
      break;
    }
    case 0x03: o.put(0x02); o.put(0x00); break;  // fuel system: closed loop
    case 0x04: o.put(u8(L.load * 2.55f)); break;
    case 0x05: o.put(u8(L.coolant + 40)); break;
    case 0x06: o.put(u8(L.stftPct * 1.28f + 128)); break;
    case 0x07: o.put(u8(L.ltftPct * 1.28f + 128)); break;
    case 0x0C: o.put16(u16(L.rpm * 4)); break;
    case 0x0D: o.put(u8(L.speed)); break;
    case 0x0E: o.put(u8((L.timingDeg + 64) * 2)); break;
    case 0x0F: o.put(u8(L.iat + 40)); break;
    case 0x10: o.put16(u16(L.maf * 100)); break;
    case 0x11: o.put(u8(L.throttle * 2.55f)); break;
    case 0x13: o.put(0x03); break;  // O2 sensors present: bank 1 sensors 1 and 2
    case 0x15: o.put(u8(L.o2Volts * 200)); o.put(0xFF); break;  // B1S2, not used for trim
    case 0x1C: o.put(0x01); break;  // OBD-II as defined by CARB
    case 0x1F: o.put16(now / 1000 > 0xFFFF ? 0xFFFF : now / 1000); break;  // run time, s
    case 0x21: o.put16(L.kmWithMil); break;
    case 0x2F: o.put(u8(L.fuelPct * 2.55f)); break;
    case 0x30: o.put(L.warmupsSinceClear); break;
    case 0x31: o.put16(L.kmSinceClear); break;
    case 0x33: o.put(101); break;  // barometric pressure, kPa
    case 0x3C: o.put16(u16((L.catTemp + 40) * 10)); break;
    case 0x42: o.put16(u16(L.volts * 1000)); break;
    case 0x43: o.put16(u16(L.load * 0.8f * 2.55f)); break;  // absolute load, a bit below calculated
    case 0x45: o.put(u8(L.throttle * 0.9f * 2.55f)); break;
    case 0x46: o.put(u8(L.ambient + 40)); break;
    case 0x49: o.put(u8(L.pedalPct * 2.55f)); break;
    case 0x4D: o.put16(L.kmWithMil ? 42 : 0); break;  // minutes with MIL on
    case 0x4E: o.put16(L.monitorsIncomplete ? 0 : 515); break;  // minutes since codes cleared
    case 0x5B: o.put(u8(L.hvBattPct * 2.55f)); break;
    case 0x5C: o.put(u8(L.oilTemp + 40)); break;
    case 0x5E: o.put16(u16(L.fuelRateLph * 20)); break;
    default: break;
  }
}

// Clear requested by the tester: codes, and on the engine ECU also the
// readiness monitors and "since clear" counters, as a real ECU does.
void clearByTester(Ecu& e) {
  clearDtcs(e);
  if (e.obd == Obd::Engine) {
    g_live.monitorsIncomplete = true;
    g_live.kmWithMil = 0;
    g_live.kmSinceClear = 0;
    g_live.warmupsSinceClear = 0;
  }
  logText(e, "codes cleared by tester");
}

size_t obdService(Ecu& e, const uint8_t* q, size_t n, uint32_t now, Out& o) {
  const uint8_t sid = q[0];
  switch (sid) {
    case 0x01: {  // current data; up to six PIDs per request
      if (n < 2 || n > 7) return negative(o, sid, kBadLength);
      o.put(0x41);
      for (size_t k = 1; k < n; k++) {
        const uint8_t pid = q[k];
        if (!pidSupported(e.obd, pid)) continue;
        o.put(pid);
        if (pid % 0x20 == 0)
          putSupportBitmap(o, e.obd, pid);
        else
          putPid(o, e, pid, now);
      }
      return o.n > 1 ? o.n : negative(o, sid, kOutOfRange);
    }
    case 0x03:    // stored codes
    case 0x07: {  // pending codes
      if (n != 1) return negative(o, sid, kBadLength);
      const uint8_t mask = sid == 0x03 ? ST_CONFIRMED : ST_PENDING;
      o.put((uint8_t)(sid + 0x40));
      const size_t countAt = o.n;
      o.put(0);
      uint8_t count = 0;
      for (int i = 0; i < e.dtcCount; i++) {
        if (!(e.dtcs[i].status & mask)) continue;
        o.put(e.dtcs[i].hi);
        o.put(e.dtcs[i].lo);
        count++;
      }
      o.p[countAt] = count;
      return o.n;
    }
    case 0x04:  // clear codes
      if (n != 1) return negative(o, sid, kBadLength);
      if (e.refuseClear) return negative(o, sid, kConditionsNotCorrect);
      clearByTester(e);
      o.put(0x44);
      return o.n;
    case 0x09: {  // vehicle information
      if (e.obd != Obd::Engine) return negative(o, sid, kServiceNotSupported);
      if (n != 2) return negative(o, sid, kBadLength);
      o.put(0x49);
      o.put(q[1]);
      switch (q[1]) {
        case 0x00:  // supported: 02 VIN, 0A ECU name
          o.put(0x40); o.put(0x40); o.put(0x00); o.put(0x00);
          return o.n;
        case 0x02:
          o.put(0x01);
          o.putBytes(g_vin, 17);
          return o.n;
        case 0x0A:
          o.put(0x01);
          o.putBytes(kEcuName, sizeof kEcuName);
          return o.n;
        default:
          return negative(o, sid, kOutOfRange);
      }
    }
    default:  // 02 freeze frame, 05, 06, 08, 0A permanent codes: not simulated
      return negative(o, sid, kServiceNotSupported);
  }
}

// UDS (ISO 14229) or KWP2000 enhanced diagnostics, depending on the ECU.
size_t diagService(Ecu& e, const uint8_t* q, size_t n, Out& o, bool* slow) {
  const uint8_t sid = q[0];
  const bool uds = e.proto == Proto::Uds;
  switch (sid) {
    case 0x10: {  // diagnostic session control
      if (n != 2) return negative(o, sid, kBadLength);
      if (!uds) {
        o.put(0x50);
        o.put(q[1]);
        return o.n;
      }
      const uint8_t sub = q[1] & 0x7F;
      if (sub < 1 || sub > 3) return negative(o, sid, kSubFunctionNotSupported);
      if (q[1] & 0x80) return 0;  // positive reply suppressed
      o.put(0x50); o.put(sub);
      o.put(0x00); o.put(0x32); o.put(0x01); o.put(0xF4);  // P2 50 ms, P2* 5 s
      return o.n;
    }
    case 0x3E:  // tester present
      if (uds && n >= 2 && (q[1] & 0x80)) return 0;
      o.put(0x7E);
      if (n >= 2) o.put(q[1] & 0x7F);
      return o.n;
    case 0x19: {  // UDS read DTC information
      if (!uds) break;
      if (n < 2) return negative(o, sid, kBadLength);
      const uint8_t sub = q[1];
      if (sub != 0x01 && sub != 0x02) return negative(o, sid, kSubFunctionNotSupported);
      if (n != 3) return negative(o, sid, kBadLength);
      const uint8_t mask = q[2];
      o.put(0x59);
      o.put(sub);
      o.put(0xFF);  // status availability mask
      if (sub == 0x01) {  // number of DTCs matching the mask
        uint16_t count = 0;
        for (int i = 0; i < e.dtcCount; i++)
          if (e.dtcs[i].status & mask) count++;
        o.put(0x01);  // ISO 14229-1 DTC format
        o.put16(count);
      } else {  // the DTCs matching the mask
        for (int i = 0; i < e.dtcCount; i++) {
          const Dtc& d = e.dtcs[i];
          if (!(d.status & mask)) continue;
          o.put(d.hi); o.put(d.lo); o.put(d.ft); o.put(d.status);
        }
      }
      *slow = true;
      return o.n;
    }
    case 0x14:  // clear diagnostic information: UDS 14 FF FF FF, KWP 14 FF 00
      if (n != (uds ? 4u : 3u)) return negative(o, sid, kBadLength);
      if (e.refuseClear) return negative(o, sid, kConditionsNotCorrect);
      clearByTester(e);
      o.put(0x54);
      if (!uds) {
        o.put(q[1]);
        o.put(q[2]);
      }
      return o.n;
    case 0x13:    // KWP read DTCs: 53 <count> <hi lo>...
    case 0x18: {  // KWP read DTCs by status: 58 <count> <hi lo status>...
      if (uds) break;
      if (n != (sid == 0x13 ? 1u : 4u)) return negative(o, sid, kBadLength);
      o.put((uint8_t)(sid + 0x40));
      const size_t countAt = o.n;
      o.put(0);
      uint8_t count = 0;
      for (int i = 0; i < e.dtcCount; i++) {
        const Dtc& d = e.dtcs[i];
        if (!isFault(d.status)) continue;
        o.put(d.hi);
        o.put(d.lo);
        if (sid == 0x18) o.put(d.status);
        count++;
      }
      o.p[countAt] = count;
      *slow = true;
      return o.n;
    }
    case 0x21:  // KWP read data by local identifier: the TPMS module's tire pressures
      if (uds || !e.tpms) break;
      if (n != 2) return negative(o, sid, kBadLength);
      if (q[1] != 0x30) return negative(o, sid, kOutOfRange);
      o.put(0x61); o.put(0x30);
      for (uint8_t b : g_live.tireRaw) o.put(b);
      return o.n;
    case 0x22:  // UDS read data by identifier: only F190 (VIN) on the engine ECU
      if (!uds) break;
      if (n != 3) return negative(o, sid, kBadLength);
      if (q[1] == 0xF1 && q[2] == 0x90 && e.obd == Obd::Engine) {
        o.put(0x62); o.put(0xF1); o.put(0x90);
        o.putBytes(g_vin, 17);
        return o.n;
      }
      return negative(o, sid, kOutOfRange);
    default:
      break;
  }
  return negative(o, sid, kServiceNotSupported);
}

// Builds the reply into buf; returns its length, 0 for no reply. Sets *slow
// for services the ECU answers with "response pending" first.
size_t handle(Ecu& e, const uint8_t* q, size_t n, uint32_t now, uint8_t* buf, bool* slow) {
  Out o{buf, 0};
  if (e.obd != Obd::None && q[0] >= 0x01 && q[0] <= 0x0A) return obdService(e, q, n, now, o);
  return diagService(e, q, n, o, slow);
}

// ISO 15765-4: ECUs don't send these negative replies to broadcast requests.
bool quietForFunctional(const uint8_t* r, size_t len) {
  return len >= 3 && r[0] == 0x7F &&
         (r[2] == kServiceNotSupported || r[2] == kSubFunctionNotSupported || r[2] == kOutOfRange);
}

void request(int i, const uint8_t* q, size_t n, bool functional, uint32_t now) {
  Ecu& e = g_ecus[i];
  Link& L = g_links[i];
  e.requests++;
  logBytes(e, "<-", q, n, functional ? "  (functional)" : "");
  L.state = Tx::Idle;  // a new request cancels any unfinished reply
  bool slow = false;
  const size_t len = handle(e, q, n, now, L.buf, &slow);
  if (len == 0) return;
  if (functional && quietForFunctional(L.buf, len)) return;
  L.len = (uint16_t)len;
  if (slow && e.pendingMs) {
    const uint8_t pending[4] = {0x03, 0x7F, q[0], kResponsePending};
    sendFrame(e, pending, sizeof pending);
    logBytes(e, "->", pending + 1, 3, "  (response pending)");
    L.state = Tx::Delayed;
    L.due = now + e.pendingMs;
    return;
  }
  startReply(i, now);
}

Ecu makeEcu(const char* key, const char* name, uint32_t reqId, int16_t ext, Proto proto, Obd obd) {
  Ecu e{};
  e.key = key;
  e.name = name;
  e.reqId = reqId;
  e.ext = ext;
  e.proto = proto;
  e.obd = obd;
  e.enabled = true;
  return e;
}

bool sameCode(const Dtc& a, const Dtc& b) { return a.hi == b.hi && a.lo == b.lo; }

int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  c = (char)toupper((unsigned char)c);
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace

// ---- Public API -----------------------------------------------------------------

void begin(SendFn send) { g_send = send; }
void setLog(LogFn log) { g_log = log; }

void reset() {
  constexpr uint8_t kStored = ST_CONFIRMED | ST_SINCE_CLEAR;

  Ecu& ecm = g_ecus[0] = makeEcu("ecm", "Engine (ECM)", 0x7E0, -1, Proto::Uds, Obd::Engine);
  addDtc(ecm, {0x03, 0x01, 0x00, kStored});  // P0301 cylinder 1 misfire
  addDtc(ecm, {0x13, 0x49, 0x00, kStored});  // P1349 VVT system
  addDtc(ecm, {0x01, 0x71, 0x00, kStored});  // P0171 system too lean

  Ecu& hv = g_ecus[1] = makeEcu("hv", "Hybrid control", 0x7E2, -1, Proto::Uds, Obd::Minimal);
  hv.refuseClear = true;  // "conditions not correct", like a hybrid system that's running

  Ecu& abs = g_ecus[2] = makeEcu("abs", "ABS / VSC", 0x7B0, -1, Proto::Kwp, Obd::None);
  abs.pendingMs = 300;  // slow module: answers "response pending" first
  addDtc(abs, {0x52, 0x41, 0x00, kStored});  // C1241 low battery voltage

  Ecu& srs = g_ecus[3] = makeEcu("srs", "Airbag (SRS)", 0x780, -1, Proto::Uds, Obd::None);
  addDtc(srs, {0x81, 0x00, 0x00, ST_ACTIVE | ST_CONFIRMED});    // B0100 active
  addDtc(srs, {0xC1, 0x00, 0x87, ST_PENDING | ST_SINCE_CLEAR});  // U0100-87 lost comm with ECM
  addDtc(srs, {0x92, 0x10, 0x00, 0x50});  // B1210 test not completed: not a fault, must be hidden

  Ecu& body = g_ecus[4] = makeEcu("body", "Body (gateway 750:40)", 0x750, 0x40, Proto::Uds, Obd::None);
  addDtc(body, {0x91, 0x23, 0x00, ST_CONFIRMED});  // B1123

  Ecu& tpms = g_ecus[5] = makeEcu("tpms", "Tire pressure (750:2A)", 0x750, 0x2A, Proto::Kwp, Obd::None);
  tpms.tpms = true;

  for (auto& L : g_links) L = Link{};

  g_live = Live{};
  g_live.rpm = 1726;
  g_live.speed = 32;
  g_live.coolant = 83;
  g_live.load = 28;
  g_live.throttle = 16;
  g_live.iat = 27;
  g_live.maf = 6.8f;
  g_live.stftPct = 1.6f;
  g_live.fuelPct = 63;
  g_live.volts = 14.1f;
  g_live.ambient = 18;
  g_live.oilTemp = 86;
  g_live.catTemp = 520;
  g_live.hvBattPct = 58;
  g_live.fuelRateLph = 1.2f;
  g_live.pedalPct = 14;
  // About 2.40, 2.40, 2.36 and 2.37 bar (35, 35, 34, 34 psi): a rear tire slightly low.
  const uint8_t tires[4] = {0xAC, 0xAC, 0xA9, 0xAA};
  memcpy(g_live.tireRaw, tires, sizeof tires);
  g_live.ltftPct = -3.1f;
  g_live.timingDeg = 12;
  g_live.o2Volts = 0.62f;
  g_live.kmWithMil = 152;
  g_live.kmSinceClear = 1830;
  g_live.warmupsSinceClear = 37;

  memcpy(g_vin, kDefaultVin, sizeof g_vin);
}

void onFrame(const CanFrame& f, uint32_t now) {
  for (int i = 0; i < kEcuCount; i++) {
    const Ecu& e = g_ecus[i];
    if (!e.enabled) continue;
    const bool physical = f.id == e.reqId;
    const bool functional = f.id == kFunctionalId && e.obd != Obd::None && e.ext < 0;
    if (!physical && !functional) continue;
    size_t off = 0;
    if (e.ext >= 0) {
      if (f.len < 2 || f.data[0] != (uint8_t)e.ext) continue;
      off = 1;
    }
    if (f.len < off + 1) continue;
    const uint8_t* d = f.data + off;
    const size_t dl = f.len - off;
    switch (d[0] >> 4) {
      case 0x0: {  // single frame request
        const size_t n = d[0] & 0x0F;
        if (n == 0 || n > dl - 1) break;
        request(i, d + 1, n, functional, now);
        break;
      }
      case 0x3:  // flow control for a multi-frame reply
        if (physical && dl >= 3) flowControl(i, d, now);
        break;
      default:  // multi-frame requests: not needed by any tester here
        break;
    }
  }
}

void poll(uint32_t now) {
  for (int i = 0; i < kEcuCount; i++) {
    Link& L = g_links[i];
    if (!g_ecus[i].enabled) {
      L.state = Tx::Idle;
      continue;
    }
    switch (L.state) {
      case Tx::Delayed:
        if (reached(now, L.due)) startReply(i, now);
        break;
      case Tx::WaitFc:
        if (reached(now, L.due)) {
          L.state = Tx::Idle;
          logText(g_ecus[i], "no flow control from tester, reply dropped");
        }
        break;
      case Tx::SendCf:
        sendConsecutive(i, now);
        break;
      case Tx::Idle:
        break;
    }
  }
}

bool nextDue(uint32_t* when) {
  bool any = false;
  for (const Link& L : g_links) {
    if (L.state != Tx::Delayed && L.state != Tx::SendCf) continue;
    if (!any || (int32_t)(L.due - *when) < 0) *when = L.due;
    any = true;
  }
  return any;
}

void animate(uint32_t now) {
  // A 40 s drive cycle: idle, accelerate to about 60 km/h, slow back down.
  static uint32_t last = now;
  const float dt = (now - last) / 1000.0f;
  last = now;
  const float t = (now % 40000) / 40000.0f;
  const float s = 0.5f - 0.5f * cosf(t * 6.2831853f);  // 0 -> 1 -> 0
  Live& L = g_live;
  L.speed = 60 * s;
  L.rpm = 750 + 1900 * s + 40 * sinf(now / 170.0f);
  L.throttle = 12 + 30 * s;
  L.load = 20 + 45 * s;
  L.maf = L.rpm * L.load / 6000.0f;
  L.timingDeg = 8 + 14 * s;
  L.o2Volts = 0.45f + 0.35f * sinf(now / 300.0f);
  L.pedalPct = 10 + 35 * s;
  L.fuelRateLph = 0.8f + 6 * s;
  L.catTemp = 480 + 180 * s;
  L.hvBattPct = 55 + 8 * cosf(t * 6.2831853f);  // charges while slowing, drains while accelerating
  L.volts = 14.0f + 0.2f * sinf(now / 900.0f);
  if (L.oilTemp < 95) L.oilTemp += 0.08f * dt;
  if (L.coolant < 90) L.coolant += 0.1f * dt;  // slowly warms up
}

int ecuCount() { return kEcuCount; }
Ecu& ecuAt(int i) { return g_ecus[i]; }

Ecu* findEcu(const char* key) {
  for (auto& e : g_ecus) {
    const char* a = e.key;
    const char* b = key;
    while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++;
    if (!*a && !*b) return &e;
  }
  return nullptr;
}

Live& live() { return g_live; }
const char* vin() { return g_vin; }

bool setVin(const char* v) {
  if (!v || strlen(v) != 17) return false;
  char up[18];
  for (int i = 0; i < 17; i++) {
    up[i] = (char)toupper((unsigned char)v[i]);
    if (up[i] < 0x21 || up[i] > 0x7E) return false;
  }
  up[17] = '\0';
  memcpy(g_vin, up, sizeof g_vin);
  return true;
}

bool parseDtc(const char* t, Dtc* out) {
  static const char kLetters[] = "PCBU";
  if (!t || strlen(t) < 5) return false;
  const char* letter = strchr(kLetters, toupper((unsigned char)t[0]));
  if (!letter || !*letter || t[1] < '0' || t[1] > '3') return false;
  const int h2 = hexVal(t[2]), h3 = hexVal(t[3]), h4 = hexVal(t[4]);
  if (h2 < 0 || h3 < 0 || h4 < 0) return false;
  Dtc d{};
  d.hi = (uint8_t)(((letter - kLetters) << 6) | ((t[1] - '0') << 4) | h2);
  d.lo = (uint8_t)((h3 << 4) | h4);
  d.status = ST_CONFIRMED | ST_SINCE_CLEAR;
  if (t[5] == '-') {  // failure-type suffix, e.g. U0100-87
    const int a = hexVal(t[6]);
    if (a < 0) return false;
    const int b = hexVal(t[7]);
    if (b < 0 || t[8]) return false;
    d.ft = (uint8_t)((a << 4) | b);
  } else if (t[5]) {
    return false;
  }
  *out = d;
  return true;
}

void formatDtc(const Dtc& d, char out[10]) {
  static const char kHex[] = "0123456789ABCDEF";
  out[0] = "PCBU"[d.hi >> 6];
  out[1] = (char)('0' + ((d.hi >> 4) & 0x03));
  out[2] = kHex[d.hi & 0x0F];
  out[3] = kHex[d.lo >> 4];
  out[4] = kHex[d.lo & 0x0F];
  out[5] = '\0';
  if (d.ft) {
    out[5] = '-';
    out[6] = kHex[d.ft >> 4];
    out[7] = kHex[d.ft & 0x0F];
    out[8] = '\0';
  }
}

bool addDtc(Ecu& e, const Dtc& d) {
  for (int i = 0; i < e.dtcCount; i++) {
    if (sameCode(e.dtcs[i], d) && e.dtcs[i].ft == d.ft) {
      e.dtcs[i].status = d.status;
      return true;
    }
  }
  if (e.dtcCount >= kMaxDtcs) return false;
  e.dtcs[e.dtcCount++] = d;
  return true;
}

bool removeDtc(Ecu& e, const Dtc& d) {
  for (int i = 0; i < e.dtcCount; i++) {
    if (!sameCode(e.dtcs[i], d) || (d.ft && e.dtcs[i].ft != d.ft)) continue;
    for (int j = i + 1; j < e.dtcCount; j++) e.dtcs[j - 1] = e.dtcs[j];
    e.dtcCount--;
    return true;
  }
  return false;
}

void clearDtcs(Ecu& e) { e.dtcCount = 0; }

}  // namespace sim
