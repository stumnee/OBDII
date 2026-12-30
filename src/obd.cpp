#include "obd.h"

#include <stdio.h>
#include <string.h>

#include "can_bus.h"

namespace obd {

const char* errorString(int code) {
  switch (code) {
    case ISOTP_ERR_TIMEOUT: return "no response";
    case ISOTP_ERR_ARGS: return "bad request";
    case ISOTP_ERR_OVERFLOW: return "response too long";
    case ISOTP_ERR_SEQUENCE: return "frame sequence error";
    case ISOTP_ERR_SEND: return "CAN send failed";
    case ERR_NEGATIVE: return "request refused by ECU";
    case ERR_UNEXPECTED: return "unexpected response";
    default: return code >= 0 ? "ok" : "error";
  }
}

const char* protoName(Proto p) {
  switch (p) {
    case Proto::Uds: return "UDS 19 02";
    case Proto::Kwp13: return "KWP 13";
    case Proto::Kwp18: return "KWP 18";
    default: return "-";
  }
}

void formatDtc(uint8_t hi, uint8_t lo, char out[6]) {
  static const char kHex[] = "0123456789ABCDEF";
  out[0] = "PCBU"[hi >> 6];
  out[1] = (char)('0' + ((hi >> 4) & 0x03));
  out[2] = kHex[hi & 0x0F];
  out[3] = kHex[lo >> 4];
  out[4] = kHex[lo & 0x0F];
  out[5] = '\0';
}

namespace {

uint8_t g_buf[512];

// Sends a single frame to the functional ID and calls onResp(rxId, data, len)
// for each single-frame reply from 0x7E8-0x7EF. If onResp returns true the
// listening window is extended (used for "response pending").
template <typename F>
void broadcast(const uint8_t* req, size_t len, uint32_t windowMs, F&& onResp) {
  CanFrame f{};
  f.id = kFunctionalId;
  f.len = 8;
  f.data[0] = (uint8_t)len;
  memcpy(f.data + 1, req, len);
  canbus::drain();
  if (!canbus::send(f)) return;

  uint32_t deadline = canbus::nowMs() + windowMs;
  CanFrame r;
  for (;;) {
    int32_t remaining = (int32_t)(deadline - canbus::nowMs());
    if (remaining <= 0) return;
    if (!canbus::receive(r, (uint32_t)remaining)) continue;
    if (r.id < 0x7E8 || r.id > 0x7EF || (r.data[0] >> 4) != 0) continue;
    size_t n = r.data[0] & 0x0F;
    if (n == 0 || n > 7 || n > (size_t)r.len - 1) continue;
    if (onResp(r.id, r.data + 1, n)) deadline = canbus::nowMs() + 5000;
  }
}

int request(const IsoTpAddr& a, const uint8_t* req, size_t len, uint32_t timeoutMs = 1000) {
  int n = isotpRequest(a, req, len, g_buf, sizeof g_buf, timeoutMs);
  if (n < 0) return n;
  if (n >= 1 && g_buf[0] == 0x7F) return ERR_NEGATIVE;
  if (n < 1 || g_buf[0] != (uint8_t)(req[0] + 0x40)) return ERR_UNEXPECTED;
  return n;
}

void setDtc(Dtc& d, uint8_t hi, uint8_t lo, int failureType, const char* note) {
  formatDtc(hi, lo, d.code);
  if (failureType > 0) snprintf(d.code + 5, sizeof d.code - 5, "-%02X", (unsigned)(failureType & 0xFF));
  snprintf(d.note, sizeof d.note, "%s", note ? note : "");
}

// UDS DTC status byte (ISO 14229 D.2).
void udsStatusNote(uint8_t st, char* out, size_t outLen) {
  out[0] = '\0';
  auto add = [&](const char* s) {
    size_t used = strlen(out);
    snprintf(out + used, outLen - used, "%s%s", used ? ", " : "", s);
  };
  if (st & 0x01) add("active");
  if (st & 0x08) add("confirmed");
  if (st & 0x04) add("pending");
  if (!(st & 0x0D) && (st & 0x20)) add("history");
}

int tryUds(const IsoTpAddr& a, Dtc* out, int max) {
  const uint8_t req[] = {0x19, 0x02, 0xFF};  // reportDTCByStatusMask, all bits
  int n = request(a, req, sizeof req);
  if (n < 0) return n;
  if (n < 3 || g_buf[1] != 0x02) return ERR_UNEXPECTED;
  int count = 0;
  for (int i = 3; i + 3 < n && count < max; i += 4) {
    uint8_t st = g_buf[i + 3];
    if (!(st & 0x2D)) continue;  // test not failed: not a fault, just "not completed"
    char note[32];
    udsStatusNote(st, note, sizeof note);
    setDtc(out[count++], g_buf[i], g_buf[i + 1], g_buf[i + 2], note);
  }
  return count;
}

int tryKwp13(const IsoTpAddr& a, Dtc* out, int max) {
  const uint8_t req[] = {0x13};  // readDiagnosticTroubleCodes
  int n = request(a, req, sizeof req);
  if (n < 0) return n;
  // Usually 53 <count> <hi lo>...; tolerate variants without the count byte.
  int start = (n >= 2 && n - 2 == g_buf[1] * 2) ? 2 : 1;
  int count = 0;
  for (int i = start; i + 1 < n && count < max; i += 2) {
    if (g_buf[i] == 0 && g_buf[i + 1] == 0) continue;
    setDtc(out[count++], g_buf[i], g_buf[i + 1], 0, "");
  }
  return count;
}

int tryKwp18(const IsoTpAddr& a, Dtc* out, int max) {
  const uint8_t req[] = {0x18, 0x00, 0xFF, 0x00};  // readDTCByStatus, all groups
  int n = request(a, req, sizeof req);
  if (n < 0) return n;
  int count = 0;
  for (int i = 2; i + 2 < n && count < max; i += 3) {
    if (g_buf[i] == 0 && g_buf[i + 1] == 0) continue;
    char note[16];
    snprintf(note, sizeof note, "status %02X", g_buf[i + 2]);
    setDtc(out[count++], g_buf[i], g_buf[i + 1], 0, note);
  }
  return count;
}

}  // namespace

int discoverObd(uint32_t* rxIds, int max, uint32_t windowMs) {
  const uint8_t req[] = {0x01, 0x00};
  int count = 0;
  broadcast(req, sizeof req, windowMs, [&](uint32_t id, const uint8_t* d, size_t n) {
    if (n < 2 || d[0] != 0x41 || d[1] != 0x00) return false;
    for (int i = 0; i < count; i++)
      if (rxIds[i] == id) return false;
    if (count < max) rxIds[count++] = id;
    return false;
  });
  return count;
}

bool probe(const IsoTpAddr& a, uint32_t timeoutMs) {
  const uint8_t req[] = {0x3E, 0x00};  // tester present
  return isotpRequest(a, req, sizeof req, g_buf, sizeof g_buf, timeoutMs) > 0;
}

int readObdDtcs(const IsoTpAddr& a, uint8_t mode, Dtc* out, int max) {
  const uint8_t req[] = {mode};
  int n = request(a, req, sizeof req);
  if (n < 0) return n;
  // On CAN: 4x <count> <hi lo>... ; bound by length rather than trusting count.
  int count = 0;
  for (int i = 2; i + 1 < n && count < max; i += 2) {
    if (g_buf[i] == 0 && g_buf[i + 1] == 0) continue;
    setDtc(out[count++], g_buf[i], g_buf[i + 1], 0, "");
  }
  return count;
}

int readEnhancedDtcs(const IsoTpAddr& a, Dtc* out, int max, Proto* used) {
  if (used) *used = Proto::None;
  int r = tryUds(a, out, max);
  if (r >= 0) {
    if (used) *used = Proto::Uds;
    return r;
  }
  r = tryKwp13(a, out, max);
  if (r >= 0) {
    if (used) *used = Proto::Kwp13;
    return r;
  }
  r = tryKwp18(a, out, max);
  if (r >= 0 && used) *used = Proto::Kwp18;
  return r;
}

int clearObdAll(int* refused) {
  const uint8_t req[] = {0x04};
  int ok = 0, no = 0;
  broadcast(req, sizeof req, 500, [&](uint32_t, const uint8_t* d, size_t n) {
    if (n >= 1 && d[0] == 0x44) ok++;
    if (n >= 3 && d[0] == 0x7F && d[1] == 0x04) {
      if (d[2] == 0x78) return true;  // pending: keep listening
      no++;
    }
    return false;
  });
  if (refused) *refused = no;
  return ok;
}

bool clearEnhanced(const IsoTpAddr& a) {
  const uint8_t uds[] = {0x14, 0xFF, 0xFF, 0xFF};
  if (request(a, uds, sizeof uds, 2000) > 0) return true;
  const uint8_t kwp[] = {0x14, 0xFF, 0x00};
  return request(a, kwp, sizeof kwp, 2000) > 0;
}

// ---- Live data -------------------------------------------------------------

namespace {
float pct(const uint8_t* d) { return d[0] * 100.0f / 255.0f; }
float temp(const uint8_t* d) { return d[0] - 40.0f; }
float raw8(const uint8_t* d) { return d[0]; }
float trim(const uint8_t* d) { return (d[0] - 128) * 100.0f / 128.0f; }
float rpm(const uint8_t* d) { return ((d[0] << 8) | d[1]) / 4.0f; }
float maf(const uint8_t* d) { return ((d[0] << 8) | d[1]) / 100.0f; }
float volts(const uint8_t* d) { return ((d[0] << 8) | d[1]) / 1000.0f; }
float u16(const uint8_t* d) { return (d[0] << 8) | d[1]; }
float timing(const uint8_t* d) { return d[0] / 2.0f - 64.0f; }
float o2v(const uint8_t* d) { return d[0] / 200.0f; }
float catTemp(const uint8_t* d) { return ((d[0] << 8) | d[1]) / 10.0f - 40.0f; }
float absLoad(const uint8_t* d) { return ((d[0] << 8) | d[1]) * 100.0f / 255.0f; }
float lambda(const uint8_t* d) { return ((d[0] << 8) | d[1]) * 2.0f / 65536.0f; }
float fuelRate(const uint8_t* d) { return ((d[0] << 8) | d[1]) / 20.0f; }

const PidDef kPids[] = {
    {0x0C, "Engine RPM", "rpm", 2, rpm, true},
    {0x0D, "Vehicle speed", "km/h", 1, raw8, true},
    {0x05, "Coolant temp", "\xC2\xB0" "C", 1, temp, true},
    {0x04, "Engine load", "%", 1, pct, true},
    {0x11, "Throttle position", "%", 1, pct, true},
    {0x0F, "Intake air temp", "\xC2\xB0" "C", 1, temp},
    {0x10, "MAF air flow", "g/s", 2, maf},
    {0x0B, "Intake pressure", "kPa", 1, raw8},
    {0x06, "Short fuel trim B1", "%", 1, trim},
    {0x07, "Long fuel trim B1", "%", 1, trim},
    {0x2F, "Fuel level", "%", 1, pct, true},
    {0x42, "Module voltage", "V", 2, volts, true},
    {0x46, "Ambient air temp", "\xC2\xB0" "C", 1, temp},
    {0x5C, "Oil temp", "\xC2\xB0" "C", 1, temp},
    {0x0E, "Timing advance", "\xC2\xB0", 1, timing},
    {0x15, "O2 sensor B1S2", "V", 2, o2v},
    {0x33, "Barometric pressure", "kPa", 1, raw8},
    {0x3C, "Catalyst temp B1S1", "\xC2\xB0" "C", 2, catTemp},
    {0x43, "Absolute load", "%", 2, absLoad},
    {0x44, "Commanded lambda", "\xCE\xBB", 2, lambda},
    {0x45, "Relative throttle", "%", 1, pct},
    {0x49, "Accelerator pedal", "%", 1, pct},
    {0x5B, "Hybrid battery", "%", 1, pct, true},
    {0x5E, "Fuel rate", "L/h", 2, fuelRate},
    {0x1F, "Run time", "s", 2, u16},
    {0x21, "Distance with MIL on", "km", 2, u16},
    {0x4D, "Time with MIL on", "min", 2, u16},
    {0x31, "Distance since codes cleared", "km", 2, u16},
    {0x4E, "Time since codes cleared", "min", 2, u16},
    {0x30, "Warm-ups since codes cleared", "", 1, raw8},
};
}  // namespace

const PidDef* pidTable(size_t* count) {
  *count = sizeof kPids / sizeof kPids[0];
  return kPids;
}

bool pidSupported(const uint8_t bitmap[32], uint8_t pid) {
  if (pid == 0) return true;
  uint8_t i = pid - 1;
  return bitmap[i / 8] & (0x80 >> (i % 8));
}

bool readSupportedPids(const IsoTpAddr& a, uint8_t bitmap[32]) {
  memset(bitmap, 0, 32);
  for (uint8_t base = 0x00; base <= 0xC0; base += 0x20) {
    const uint8_t req[] = {0x01, base};
    int n = request(a, req, sizeof req);
    if (n < 6 || g_buf[1] != base) return base > 0;
    memcpy(bitmap + base / 8, g_buf + 2, 4);
    if (!(g_buf[5] & 0x01)) break;  // next range not supported
  }
  return true;
}

bool readPid(const IsoTpAddr& a, const PidDef& def, float* value) {
  const uint8_t req[] = {0x01, def.pid};
  int n = request(a, req, sizeof req, 300);
  if (n < 2 + def.bytes || g_buf[1] != def.pid) return false;
  *value = def.calc(g_buf + 2);
  return true;
}

bool readVin(const IsoTpAddr& a, char out[18]) {
  const uint8_t req[] = {0x09, 0x02};
  int n = request(a, req, sizeof req);
  if (n < 3 + 17) return false;  // 49 02 01 + 17 chars
  const uint8_t* v = g_buf + n - 17;
  for (int i = 0; i < 17; i++) out[i] = (v[i] >= 0x21 && v[i] <= 0x7E) ? (char)v[i] : '?';
  out[17] = '\0';
  return true;
}

namespace {
// SAE J1979 PID 01 byte B (bits 0-2) and bytes C/D (bits 0-7).
const char* const kCommonMonitors[3] = {"Misfire", "Fuel system", "Components"};
const char* const kSparkMonitors[8] = {"Catalyst", "Heated catalyst", "EVAP system", "Secondary air",
                                       "A/C refrigerant", "O2 sensor", "O2 sensor heater", "EGR system"};
const char* const kDieselMonitors[8] = {"NMHC catalyst", "NOx / SCR", nullptr, "Boost pressure",
                                        nullptr, "Exhaust gas sensor", "PM filter", "EGR / VVT"};
}  // namespace

bool readMonitors(const IsoTpAddr& a, MonitorStatus* out) {
  const uint8_t req[] = {0x01, 0x01};
  int n = request(a, req, sizeof req, 300);
  if (n < 6 || g_buf[1] != 0x01) return false;
  const uint8_t A = g_buf[2], B = g_buf[3], C = g_buf[4], D = g_buf[5];
  out->mil = A & 0x80;
  out->dtcCount = A & 0x7F;
  out->diesel = B & 0x08;
  out->count = 0;
  for (int i = 0; i < 3; i++)
    if (B & (1 << i)) out->monitors[out->count++] = {kCommonMonitors[i], !(B & (0x10 << i))};
  const char* const* names = out->diesel ? kDieselMonitors : kSparkMonitors;
  for (int i = 0; i < 8; i++)
    if ((C & (1 << i)) && names[i]) out->monitors[out->count++] = {names[i], !(D & (1 << i))};
  return true;
}

int readToyotaTpms(TireReading* out, int max, uint8_t* raw, int* rawLen) {
  IsoTpAddr a;
  a.txId = 0x750;
  a.rxId = 0x758;
  a.txExt = 0x2A;
  a.rxExt = 0x2A;
  const uint8_t req[] = {0x21, 0x30};
  int n = request(a, req, sizeof req, 500);
  *rawLen = n > 0 ? n : 0;
  if (n > 0) memcpy(raw, g_buf, n);
  if (n < 0) return n;
  if (n < 3 || g_buf[0] != 0x61 || g_buf[1] != 0x30) return ERR_UNEXPECTED;
  int tires = n - 2 < max ? n - 2 : max;
  for (int i = 0; i < tires; i++) {
    out[i].raw = g_buf[2 + i];
    out[i].kpa = (g_buf[2 + i] * 0.011859f + 0.35653f) * 100.0f;
  }
  return tires;
}

}  // namespace obd
