#pragma once
// Thin CAN interface. The firmware implements it with the ESP32 TWAI driver
// (can_bus_esp32.cpp); host tests implement it with a simulated car.
#include <stddef.h>
#include <stdint.h>

struct CanFrame {
  uint32_t id;  // 11-bit standard identifier
  uint8_t len;
  uint8_t data[8];
};

namespace canbus {
bool begin(int txPin, int rxPin);                   // 500 kbit/s, 11-bit IDs 0x700-0x7FF
bool send(const CanFrame& f);
bool receive(CanFrame& f, uint32_t timeoutMs);      // false on timeout
void drain();                                       // discard queued frames
uint32_t nowMs();
void service();                                     // call from loop(): bus-off recovery
void statusString(char* out, size_t outLen);
// Wiring check with the CAN controller stopped for a few ms: is the
// transceiver driving RX, and does a pulse on TX come back on RX? Sends one
// 20 us dominant pulse onto the bus (other nodes see one error frame).
void selfTest(char* out, size_t outLen);
// Bench diagnostic: stops CAN and holds TX low (dominant) for ms, so CTX and
// the bus voltages can be measured with a multimeter. Never on a car.
void holdTxLow(uint32_t ms);
// Bench diagnostic: pulses every safe GPIO low in turn and watches the others
// for the transceiver's echo, to find which pins CTX and CRX are really on.
void findPins(char* out, size_t outLen);
// Bench diagnostic: stops CAN and watches the RX pin for ms, counting how often
// the transceiver output goes low, i.e. whether this node hears other nodes.
void listenRx(uint32_t ms, char* out, size_t outLen);
// Bench diagnostic: sends one frame on id and reports whether another node
// acknowledged it within ms. Unacknowledged, the frame repeats for the whole
// ms (traffic for 'listen' on the other board), then is aborted.
void pingTest(uint32_t id, uint32_t ms, char* out, size_t outLen);
}  // namespace canbus
