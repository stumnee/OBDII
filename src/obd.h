#pragma once
// OBD2 (SAE J1979) and manufacturer-enhanced (UDS / KWP2000-on-CAN) services.
#include <stddef.h>
#include <stdint.h>

#include "isotp.h"

namespace obd {

constexpr uint32_t kFunctionalId = 0x7DF;  // OBD2 broadcast request ID

enum : int {
  ERR_NEGATIVE = -10,    // ECU answered 7F (service refused / not supported)
  ERR_UNEXPECTED = -11,  // malformed or unexpected reply
};
const char* errorString(int code);

// Decodes the 2-byte J2012 DTC encoding into e.g. "P0301".
void formatDtc(uint8_t hi, uint8_t lo, char out[6]);

struct Dtc {
  char code[10];  // "P0301", or "U0100-87" when UDS reports a failure-type byte
  char note[32];  // status description, may be empty
};

enum class Proto : uint8_t { None, Uds, Kwp13, Kwp18 };
const char* protoName(Proto p);

// Broadcasts 01 00 and returns the response IDs (0x7E8-0x7EF) of emission ECUs.
int discoverObd(uint32_t* rxIds, int max, uint32_t windowMs = 150);

// Tester-present probe: true if anything at all answers (even a refusal).
bool probe(const IsoTpAddr& a, uint32_t timeoutMs = 150);

// Generic OBD2 DTCs. mode: 0x03 stored, 0x07 pending, 0x0A permanent.
int readObdDtcs(const IsoTpAddr& a, uint8_t mode, Dtc* out, int max);

// Manufacturer DTCs from any module. Tries UDS 19 02, then KWP 13, then KWP 18.
int readEnhancedDtcs(const IsoTpAddr& a, Dtc* out, int max, Proto* used);

// Mode 04 broadcast. Returns how many ECUs confirmed; *refused counts 7F replies.
int clearObdAll(int* refused);
// UDS 14 FF FF FF, falling back to KWP 14 FF 00.
bool clearEnhanced(const IsoTpAddr& a);

struct PidDef {
  uint8_t pid;
  const char* name;
  const char* unit;
  uint8_t bytes;
  float (*calc)(const uint8_t* d);
  bool dash = false;  // a headline reading: the app shows it as a dashboard tile
};
const PidDef* pidTable(size_t* count);
bool readSupportedPids(const IsoTpAddr& a, uint8_t bitmap[32]);
bool pidSupported(const uint8_t bitmap[32], uint8_t pid);
bool readPid(const IsoTpAddr& a, const PidDef& def, float* value);

bool readVin(const IsoTpAddr& a, char out[18]);

// Mode 01 PID 01: MIL, stored-code count and the readiness monitors.
struct Monitor {
  const char* name;
  bool complete;
};
struct MonitorStatus {
  bool mil;
  uint8_t dtcCount;
  bool diesel;
  int count;            // monitors this ECU supports
  Monitor monitors[11];
};
bool readMonitors(const IsoTpAddr& a, MonitorStatus* out);

// Toyota tire pressures from the TPMS module behind the body gateway (750:2A),
// KWP 21 30 -> 61 30 <one byte per tire>. Community-sourced (Prius and
// similar); other models may use another address or request.
// bar = raw * 0.011859 + 0.35653.
struct TireReading {
  uint8_t raw;
  float kpa;
};
// Returns the number of tires read, or a negative error. raw gets the reply.
int readToyotaTpms(TireReading* out, int max, uint8_t* raw, int* rawLen);

}  // namespace obd
