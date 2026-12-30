// Host-side CAN bus wired to the vehicle simulator in src/fake_ecu/, so the
// tests run the scanner code against the same fake car as the bench ESP32.
// Time is simulated: waiting jumps straight to the next scheduled reply.
#include <cstdio>
#include <deque>

#include "../src/can_bus.h"
#include "../src/fake_ecu/vehicle_sim.h"

namespace {

std::deque<CanFrame> g_rx;  // frames from the car, waiting for the scanner
uint32_t g_now = 0;

bool capture(const CanFrame& f) {
  g_rx.push_back(f);
  return true;
}

}  // namespace

namespace canbus {
bool begin(int, int) { return true; }

bool send(const CanFrame& f) {
  sim::onFrame(f, g_now);
  sim::poll(g_now);
  return true;
}

bool receive(CanFrame& f, uint32_t timeoutMs) {
  const uint32_t deadline = g_now + timeoutMs;
  for (;;) {
    sim::poll(g_now);
    if (!g_rx.empty()) {
      f = g_rx.front();
      g_rx.pop_front();
      return true;
    }
    uint32_t due;
    if (!sim::nextDue(&due) || (int32_t)(due - deadline) > 0) {
      g_now = deadline;
      return false;
    }
    g_now = (int32_t)(due - g_now) > 0 ? due : g_now + 1;
  }
}

void drain() { g_rx.clear(); }
uint32_t nowMs() { return g_now; }
void service() {}
void statusString(char* out, size_t n) { snprintf(out, n, "sim"); }
}  // namespace canbus

void setupFakeCar() {
  g_rx.clear();
  sim::begin(capture);
  sim::reset();
}
