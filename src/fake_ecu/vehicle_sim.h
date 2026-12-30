#pragma once
// A simulated Toyota for bench testing: engine, hybrid, ABS, airbag, and a body
// module and tire pressure (TPMS) module behind the 0x750 gateway, answering OBD2, UDS and KWP2000 requests
// over ISO-TP. Plain C++ with no Arduino dependency: the fake-ECU firmware
// drives it from the TWAI driver and the host tests drive it from a simulated
// bus, so both run the same car.
#include <stddef.h>
#include <stdint.h>

#include "../can_bus.h"

namespace sim {

constexpr int kMaxDtcs = 16;

// DTC status bits, UDS style (ISO 14229). OBD2 mode 03 reports confirmed
// codes and mode 07 pending ones.
enum : uint8_t {
  ST_ACTIVE = 0x01,       // test failing right now
  ST_PENDING = 0x04,      // failed this or the last drive cycle
  ST_CONFIRMED = 0x08,    // stored; engine codes turn the MIL on
  ST_SINCE_CLEAR = 0x20,  // failed since codes were last cleared
};

enum class Proto : uint8_t { Uds, Kwp };              // enhanced diagnostics
enum class Obd : uint8_t { None, Engine, Minimal };  // OBD2: none, full engine set, PID 01 only

struct Dtc {
  uint8_t hi, lo;  // two-byte code: P0301 = 03 01
  uint8_t ft;      // UDS failure-type byte, 0 = none
  uint8_t status;  // ST_* bits
};

struct Ecu {
  const char* key;     // console name
  const char* name;
  uint32_t reqId;      // tester -> ECU; replies go to reqId + 8
  int16_t ext;         // extended-address byte, -1 = normal addressing
  Proto proto;
  Obd obd;
  bool enabled;        // false: ignores the bus, as if unplugged
  bool refuseClear;    // answers clear requests with 7F xx 22 (conditions not correct)
  uint16_t pendingMs;  // >0: code reads get 7F xx 78 first and the real reply this much later
  bool tpms;           // tire pressure module: answers KWP 21 30 with the tire bytes
  uint32_t requests;   // requests handled
  uint8_t dtcCount;
  Dtc dtcs[kMaxDtcs];
};

struct Live {
  float rpm, speed, coolant, load, throttle, iat, maf, stftPct, ltftPct, timingDeg, o2Volts;
  float fuelPct, volts, ambient, oilTemp, catTemp, hvBattPct, fuelRateLph, pedalPct;
  uint8_t tireRaw[4];  // TPMS bytes; bar = raw * 0.011859 + 0.35653
  uint16_t kmWithMil, kmSinceClear;
  uint8_t warmupsSinceClear;
  bool monitorsIncomplete;  // readiness monitors reset by a clear
};

using SendFn = bool (*)(const CanFrame&);
using LogFn = void (*)(const char* line);

void begin(SendFn send);
void setLog(LogFn log);  // nullptr = quiet
void reset();            // restore the default car

void onFrame(const CanFrame& f, uint32_t nowMs);  // every frame received from the bus
void poll(uint32_t nowMs);                         // sends replies that are due; call often
bool nextDue(uint32_t* whenMs);                    // earliest scheduled send, if any
void animate(uint32_t nowMs);                      // move live data along a drive cycle

int ecuCount();
Ecu& ecuAt(int i);
Ecu* findEcu(const char* key);
Live& live();
const char* vin();
bool setVin(const char* vin);

bool parseDtc(const char* text, Dtc* out);  // "P0301" or "U0100-87"; status = confirmed
void formatDtc(const Dtc& d, char out[10]);
bool addDtc(Ecu& e, const Dtc& d);     // updates the status if the code already exists
bool removeDtc(Ecu& e, const Dtc& d);  // a code without failure type matches any
void clearDtcs(Ecu& e);

}  // namespace sim
