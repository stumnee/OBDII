// Host tests: run ./host_test/run.sh
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../src/fake_ecu/vehicle_sim.h"
#include "../src/obd.h"

void setupFakeCar();

static int g_fail = 0;
#define CHECK(cond)                                                \
  do {                                                             \
    if (!(cond)) {                                                 \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);  \
      g_fail++;                                                    \
    }                                                              \
  } while (0)
#define CHECK_STR(a, b) CHECK(std::strcmp((a), (b)) == 0)

static IsoTpAddr phys(uint32_t tx, int ext = -1) {
  IsoTpAddr a;
  a.txId = tx;
  a.rxId = tx + 8;
  a.txExt = ext;
  a.rxExt = ext;
  return a;
}

int main() {
  char s[6];
  obd::formatDtc(0x03, 0x01, s); CHECK_STR(s, "P0301");
  obd::formatDtc(0x13, 0x49, s); CHECK_STR(s, "P1349");
  obd::formatDtc(0x52, 0x41, s); CHECK_STR(s, "C1241");
  obd::formatDtc(0x81, 0x00, s); CHECK_STR(s, "B0100");
  obd::formatDtc(0xC1, 0x00, s); CHECK_STR(s, "U0100");
  obd::formatDtc(0xFF, 0xFF, s); CHECK_STR(s, "U3FFF");

  setupFakeCar();
  obd::Dtc d[16];

  // Functional discovery finds engine + hybrid.
  uint32_t ids[8];
  int n = obd::discoverObd(ids, 8);
  CHECK(n == 2);
  CHECK(ids[0] == 0x7E8 && ids[1] == 0x7EA);

  // Mode 03, multi-frame response.
  n = obd::readObdDtcs(phys(0x7E0), 0x03, d, 16);
  CHECK(n == 3);
  CHECK_STR(d[0].code, "P0301");
  CHECK_STR(d[1].code, "P1349");
  CHECK_STR(d[2].code, "P0171");
  CHECK(obd::readObdDtcs(phys(0x7E0), 0x07, d, 16) == 0);
  CHECK(obd::readObdDtcs(phys(0x7E0), 0x0A, d, 16) == obd::ERR_NEGATIVE);

  // VIN over multi-frame.
  char vin[18];
  CHECK(obd::readVin(phys(0x7E0), vin));
  CHECK_STR(vin, "JTDKN3DU5A0123456");

  // Supported PIDs + live values.
  uint8_t bm[32];
  CHECK(obd::readSupportedPids(phys(0x7E0), bm));
  CHECK(obd::pidSupported(bm, 0x0C));
  CHECK(obd::pidSupported(bm, 0x05));
  CHECK(!obd::pidSupported(bm, 0x0B));
  CHECK(obd::pidSupported(bm, 0x21));
  CHECK(!obd::pidSupported(bm, 0x0A));
  size_t pc;
  const obd::PidDef* pids = obd::pidTable(&pc);
  float v = 0;
  CHECK(obd::readPid(phys(0x7E0), pids[0], &v));  // RPM
  CHECK(std::fabs(v - 1726.0f) < 0.01f);
  CHECK(obd::readPid(phys(0x7E0), pids[2], &v));  // coolant
  CHECK(std::fabs(v - 83.0f) < 0.01f);

  // ABS: UDS refused -> KWP 13 with response-pending.
  obd::Proto p;
  n = obd::readEnhancedDtcs(phys(0x7B0), d, 16, &p);
  CHECK(n == 1);
  CHECK(p == obd::Proto::Kwp13);
  CHECK_STR(d[0].code, "C1241");

  // Airbag: UDS multi-frame, failure-type suffix, status notes, filtering.
  n = obd::readEnhancedDtcs(phys(0x780), d, 16, &p);
  CHECK(n == 2);
  CHECK(p == obd::Proto::Uds);
  CHECK_STR(d[0].code, "B0100");
  CHECK_STR(d[0].note, "active, confirmed");
  CHECK_STR(d[1].code, "U0100-87");
  CHECK_STR(d[1].note, "pending");

  // Extended addressing via the 0x750 gateway.
  CHECK(obd::probe(phys(0x750, 0x40)));
  CHECK(!obd::probe(phys(0x750, 0x41)));
  n = obd::readEnhancedDtcs(phys(0x750, 0x40), d, 16, &p);
  CHECK(n == 1);
  CHECK_STR(d[0].code, "B1123");
  CHECK_STR(d[0].note, "confirmed");

  // Missing ECU.
  CHECK(!obd::probe(phys(0x7C0)));
  CHECK(obd::readEnhancedDtcs(phys(0x7C0), d, 16, &p) == ISOTP_ERR_TIMEOUT);

  // Clear: engine confirms, hybrid refuses.
  int refused = -1;
  CHECK(obd::clearObdAll(&refused) == 1);
  CHECK(refused == 1);

  // Request too long for a single frame.
  uint8_t big[8] = {0}, resp[8];
  CHECK(isotpRequest(phys(0x7E0), big, 8, resp, sizeof resp) == ISOTP_ERR_ARGS);

  // ---- Simulator behaviour (the same code runs on the bench ESP32) ----

  // Mode 04 really cleared the engine; readiness monitors now incomplete.
  CHECK(obd::readObdDtcs(phys(0x7E0), 0x03, d, 16) == 0);
  {
    const uint8_t q[] = {0x01, 0x01};
    uint8_t r[16];
    n = isotpRequest(phys(0x7E0), q, sizeof q, r, sizeof r);
    CHECK(n == 6 && r[2] == 0x00 && r[5] == 0x65);  // MIL off, no codes, monitors incomplete
  }

  setupFakeCar();
  // Engine also answers UDS.
  n = obd::readEnhancedDtcs(phys(0x7E0), d, 16, &p);
  CHECK(n == 3);
  CHECK(p == obd::Proto::Uds);
  // Enhanced clear: airbag (UDS), ABS (UDS form refused, KWP form accepted), hybrid refuses.
  CHECK(obd::clearEnhanced(phys(0x780)));
  CHECK(obd::readEnhancedDtcs(phys(0x780), d, 16, &p) == 0);
  CHECK(obd::clearEnhanced(phys(0x7B0)));
  CHECK(obd::readEnhancedDtcs(phys(0x7B0), d, 16, &p) == 0);
  CHECK(!obd::clearEnhanced(phys(0x7E2)));

  // Several PIDs in one request.
  {
    const uint8_t q[] = {0x01, 0x0C, 0x05};
    uint8_t r[16];
    n = isotpRequest(phys(0x7E0), q, sizeof q, r, sizeof r);
    CHECK(n == 6 && r[0] == 0x41 && r[1] == 0x0C && r[2] == 0x1A && r[3] == 0xF8 &&
          r[4] == 0x05 && r[5] == 0x7B);
  }
  // Unsupported PID: negative reply when asked directly, silence on broadcast.
  {
    const uint8_t q[] = {0x01, 0x0A};
    uint8_t r[16];
    n = isotpRequest(phys(0x7E0), q, sizeof q, r, sizeof r);
    CHECK(n == 3 && r[0] == 0x7F && r[2] == 0x31);
    CanFrame f{};
    f.id = 0x7DF;
    f.len = 8;
    f.data[0] = 0x02;
    f.data[1] = 0x01;
    f.data[2] = 0x0A;
    canbus::drain();
    canbus::send(f);
    CHECK(!canbus::receive(f, 200));
  }

  // Flow control from other testers: block size 1, then STmin 10 ms.
  {
    CanFrame req{}, fc{}, r;
    req.id = fc.id = 0x7E0;
    req.len = fc.len = 8;
    req.data[0] = 0x02;
    req.data[1] = 0x09;
    req.data[2] = 0x02;
    fc.data[0] = 0x30;
    fc.data[1] = 0x01;  // block size 1
    canbus::drain();
    canbus::send(req);
    CHECK(canbus::receive(r, 100) && r.id == 0x7E8 && r.data[0] == 0x10 && r.data[1] == 20);
    canbus::send(fc);
    CHECK(canbus::receive(r, 100) && r.data[0] == 0x21);
    CHECK(!canbus::receive(r, 100));  // block done: waits for the next flow control
    canbus::send(fc);
    CHECK(canbus::receive(r, 100) && r.data[0] == 0x22);

    fc.data[1] = 0x00;
    fc.data[2] = 0x0A;  // STmin 10 ms
    canbus::send(req);
    CHECK(canbus::receive(r, 100) && r.data[0] == 0x10);
    canbus::send(fc);
    CHECK(canbus::receive(r, 100) && r.data[0] == 0x21);
    const uint32_t t1 = canbus::nowMs();
    CHECK(canbus::receive(r, 100) && r.data[0] == 0x22);
    CHECK(canbus::nowMs() - t1 >= 10);

    // No flow control at all: the ECU gives up and still answers the next request.
    canbus::send(req);
    CHECK(canbus::receive(r, 100) && r.data[0] == 0x10);
    CHECK(!canbus::receive(r, 1500));
    CHECK(obd::probe(phys(0x7E0)));
  }

  // Readiness: MIL on with 3 stored codes, spark engine, monitors complete.
  {
    obd::MonitorStatus m;
    CHECK(obd::readMonitors(phys(0x7E0), &m));
    CHECK(m.mil && m.dtcCount == 3 && !m.diesel);
    CHECK(m.count == 7);  // misfire, fuel, components + catalyst, EVAP, O2 sensor, O2 heater
    CHECK_STR(m.monitors[0].name, "Misfire");
    CHECK_STR(m.monitors[3].name, "Catalyst");
    bool allComplete = true;
    for (int i = 0; i < m.count; i++) allComplete = allComplete && m.monitors[i].complete;
    CHECK(allComplete);
    // After a clear the four catalyst/EVAP/O2 monitors start over.
    sim::live().monitorsIncomplete = true;
    CHECK(obd::readMonitors(phys(0x7E0), &m));
    int incomplete = 0;
    for (int i = 0; i < m.count; i++) incomplete += !m.monitors[i].complete;
    CHECK(incomplete == 4);
    sim::live().monitorsIncomplete = false;
  }

  // Toyota TPMS behind the gateway at 750:2A.
  {
    obd::TireReading t[8];
    uint8_t raw[64];
    int rawLen = 0;
    n = obd::readToyotaTpms(t, 8, raw, &rawLen);
    CHECK(n == 4);
    CHECK(rawLen == 6 && raw[0] == 0x61 && raw[1] == 0x30);
    CHECK(t[0].raw == 0xAC && std::fabs(t[0].kpa - 239.6f) < 0.2f);  // 172 * 1.1859 + 35.653
    CHECK(t[2].kpa < t[0].kpa);
    CHECK(obd::probe(phys(0x750, 0x2A)));
    sim::findEcu("tpms")->enabled = false;
    CHECK(obd::readToyotaTpms(t, 8, raw, &rawLen) < 0);
    sim::findEcu("tpms")->enabled = true;
  }

  // New live PIDs decode.
  {
    uint8_t bm[32];
    CHECK(obd::readSupportedPids(phys(0x7E0), bm));
    CHECK(obd::pidSupported(bm, 0x5B) && obd::pidSupported(bm, 0x3C) && !obd::pidSupported(bm, 0x44));
    size_t count;
    const obd::PidDef* pids = obd::pidTable(&count);
    for (size_t i = 0; i < count; i++) {
      float v;
      if (pids[i].pid == 0x42) { CHECK(obd::readPid(phys(0x7E0), pids[i], &v) && std::fabs(v - 14.1f) < 0.3f); }
      if (pids[i].pid == 0x33) { CHECK(obd::readPid(phys(0x7E0), pids[i], &v) && v == 101); }
      if (pids[i].pid == 0x2F) { CHECK(obd::readPid(phys(0x7E0), pids[i], &v) && std::fabs(v - 63) < 1); }
    }
  }

  // Console API: add a pending code, unplug a module, slow module, reset.
  {
    sim::Dtc x;
    CHECK(sim::parseDtc("U0100-87", &x) && x.hi == 0xC1 && x.lo == 0x00 && x.ft == 0x87);
    CHECK(!sim::parseDtc("P0", &x));
    CHECK(!sim::parseDtc("X0301", &x));
    CHECK(!sim::parseDtc("P0301-", &x));
    CHECK(sim::parseDtc("p0420", &x));
    x.status = sim::ST_PENDING;
    CHECK(sim::addDtc(*sim::findEcu("ECM"), x));
    CHECK(obd::readObdDtcs(phys(0x7E0), 0x07, d, 16) == 1);
    CHECK_STR(d[0].code, "P0420");
    CHECK(sim::removeDtc(*sim::findEcu("ecm"), x));
    CHECK(obd::readObdDtcs(phys(0x7E0), 0x07, d, 16) == 0);

    sim::findEcu("srs")->enabled = false;
    CHECK(!obd::probe(phys(0x780)));
    sim::findEcu("srs")->enabled = true;
    CHECK(obd::probe(phys(0x780)));

    sim::findEcu("body")->pendingMs = 800;
    n = obd::readEnhancedDtcs(phys(0x750, 0x40), d, 16, &p);
    CHECK(n == 1);

    CHECK(sim::setVin("jtdkn3du5a0999999"));
    CHECK(obd::readVin(phys(0x7E0), vin));
    CHECK_STR(vin, "JTDKN3DU5A0999999");
    CHECK(!sim::setVin("SHORT"));

    sim::reset();
    CHECK(obd::readObdDtcs(phys(0x7E0), 0x03, d, 16) == 3);
  }

  if (g_fail) {
    std::printf("%d check(s) failed\n", g_fail);
    return 1;
  }
  std::printf("all host tests passed\n");
  return 0;
}
