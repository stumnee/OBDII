#include <Arduino.h>
#include <stdio.h>

#include "can_bus.h"
#include "driver/twai.h"

namespace canbus {

namespace {
int g_txPin = -1, g_rxPin = -1;
}

bool begin(int txPin, int rxPin) {
  g_txPin = txPin;
  g_rxPin = rxPin;
  twai_general_config_t g =
      TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)txPin, (gpio_num_t)rxPin, TWAI_MODE_NORMAL);
  g.rx_queue_len = 64;
  g.tx_queue_len = 8;
  twai_timing_config_t t = TWAI_TIMING_CONFIG_500KBITS();

  // Hardware filter: accept only 11-bit IDs 0x700-0x7FF (the diagnostic
  // range), so normal powertrain traffic doesn't flood the receive queue.
  twai_filter_config_t f;
  f.acceptance_code = 0x700u << 21;
  f.acceptance_mask = (0x0FFu << 21) | 0x1FFFFFu;  // 1 = don't care
  f.single_filter = true;

  if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
  return twai_start() == ESP_OK;
}

bool send(const CanFrame& fr) {
  twai_message_t m = {};
  m.identifier = fr.id;
  m.data_length_code = fr.len;
  memcpy(m.data, fr.data, fr.len);
  return twai_transmit(&m, pdMS_TO_TICKS(50)) == ESP_OK;
}

bool receive(CanFrame& fr, uint32_t timeoutMs) {
  const uint32_t deadline = millis() + timeoutMs;
  for (;;) {
    int32_t remaining = (int32_t)(deadline - millis());
    if (remaining < 0) return false;
    twai_message_t m;
    if (twai_receive(&m, pdMS_TO_TICKS(remaining)) != ESP_OK) return false;
    if (m.extd || m.rtr) continue;
    fr.id = m.identifier;
    fr.len = m.data_length_code > 8 ? 8 : m.data_length_code;
    memcpy(fr.data, m.data, fr.len);
    return true;
  }
}

void drain() {
  twai_message_t m;
  while (twai_receive(&m, 0) == ESP_OK) {
  }
}

uint32_t nowMs() { return millis(); }

void service() {
  twai_status_info_t s;
  if (twai_get_status_info(&s) != ESP_OK) return;
  if (s.state == TWAI_STATE_BUS_OFF) {
    twai_initiate_recovery();
  } else if (s.state == TWAI_STATE_STOPPED) {
    twai_start();
  }
}

void statusString(char* out, size_t outLen) {
  twai_status_info_t s;
  if (twai_get_status_info(&s) != ESP_OK) {
    snprintf(out, outLen, "driver not running");
    return;
  }
  const char* state = "?";
  switch (s.state) {
    case TWAI_STATE_STOPPED: state = "stopped"; break;
    case TWAI_STATE_RUNNING: state = "running"; break;
    case TWAI_STATE_BUS_OFF: state = "BUS-OFF"; break;
    case TWAI_STATE_RECOVERING: state = "recovering"; break;
  }
  snprintf(out, outLen, "%s, tx_err=%u rx_err=%u bus_err=%u tx_failed=%u rx_missed=%u", state,
           (unsigned)s.tx_error_counter, (unsigned)s.rx_error_counter, (unsigned)s.bus_error_count,
           (unsigned)s.tx_failed_count, (unsigned)s.rx_missed_count);
}

void holdTxLow(uint32_t ms) {
  if (g_txPin < 0) return;
  const int tx = g_txPin, rx = g_rxPin;
  twai_stop();
  twai_driver_uninstall();
  gpio_reset_pin((gpio_num_t)tx);
  gpio_reset_pin((gpio_num_t)rx);
  pinMode(rx, INPUT);
  pinMode(tx, OUTPUT);
  digitalWrite(tx, LOW);
  delay(ms);
  digitalWrite(tx, HIGH);
  gpio_reset_pin((gpio_num_t)tx);
  gpio_reset_pin((gpio_num_t)rx);
  begin(tx, rx);
}

void findPins(char* out, size_t outLen) {
  // Never touched: 1/3 (USB serial), 6-11 (flash). 34-39 are input-only.
  static const int kDrive[] = {0, 2, 4, 5, 12, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33};
  static const int kSenseOnly[] = {3, 34, 35, 36, 39};  // 3 is read without reconfiguring
  constexpr int kDriveN = sizeof kDrive / sizeof kDrive[0];
  constexpr int kSenseN = kDriveN + sizeof kSenseOnly / sizeof kSenseOnly[0];
  int sense[kSenseN];
  for (int i = 0; i < kDriveN; i++) sense[i] = kDrive[i];
  for (int i = kDriveN; i < kSenseN; i++) sense[i] = kSenseOnly[i - kDriveN];

  if (g_txPin >= 0) {
    twai_stop();
    twai_driver_uninstall();
  }
  for (int p : kDrive) {
    gpio_reset_pin((gpio_num_t)p);
    gpio_set_pull_mode((gpio_num_t)p, GPIO_FLOATING);
    gpio_set_direction((gpio_num_t)p, GPIO_MODE_INPUT);
  }
  for (int p : {34, 35, 36, 39}) gpio_set_direction((gpio_num_t)p, GPIO_MODE_INPUT);

  int found = 0;
  size_t used = 0;
  out[0] = '\0';
  for (int p : kDrive) {
    gpio_set_direction((gpio_num_t)p, GPIO_MODE_OUTPUT);
    gpio_set_level((gpio_num_t)p, 1);
    delayMicroseconds(50);
    int before[kSenseN], after[kSenseN];
    for (int i = 0; i < kSenseN; i++) before[i] = gpio_get_level((gpio_num_t)sense[i]);
    gpio_set_level((gpio_num_t)p, 0);
    delayMicroseconds(20);
    for (int i = 0; i < kSenseN; i++) after[i] = gpio_get_level((gpio_num_t)sense[i]);
    gpio_set_level((gpio_num_t)p, 1);
    delayMicroseconds(50);
    gpio_set_direction((gpio_num_t)p, GPIO_MODE_INPUT);
    for (int i = 0; i < kSenseN; i++) {
      if (sense[i] == p || !before[i] || after[i]) continue;
      found++;
      used += snprintf(out + used, used < outLen ? outLen - used : 0,
                       "ECHO: pulling GPIO%d low pulls GPIO%d low -> CTX is on GPIO%d, CRX on GPIO%d\n",
                       p, sense[i], p, sense[i]);
      if (used >= outLen) used = outLen - 1;
    }
  }

  // Leave the pins as plain inputs and restart CAN on the configured pins.
  for (int p : kDrive) gpio_reset_pin((gpio_num_t)p);
  if (g_txPin >= 0) begin(g_txPin, g_rxPin);
  if (!found)
    snprintf(out + used, outLen - used,
             "NO ECHO on any pin pair: the transceiver isn't transmitting at all (module power, "
             "or a faulty module), or CTX/CRX are on the TX/RX or flash pins this test skips");
}

void listenRx(uint32_t ms, char* out, size_t outLen) {
  if (g_txPin < 0) {
    snprintf(out, outLen, "CAN driver not started");
    return;
  }
  const int tx = g_txPin, rx = g_rxPin;
  twai_stop();
  twai_driver_uninstall();
  gpio_reset_pin((gpio_num_t)tx);
  gpio_reset_pin((gpio_num_t)rx);
  gpio_set_level((gpio_num_t)tx, 1);  // stay recessive while listening
  gpio_set_direction((gpio_num_t)tx, GPIO_MODE_OUTPUT);
  gpio_set_direction((gpio_num_t)rx, GPIO_MODE_INPUT);

  // Sample the pad in a tight loop (a few MHz; a 500 kbit/s bit lasts 2 us).
  uint32_t samples = 0, lows = 0, falls = 0;
  int prev = 1;
  const uint32_t start = millis();
  while (millis() - start < ms) {
    for (int i = 0; i < 1000; i++) {
      const int v = gpio_get_level((gpio_num_t)rx);
      if (!v) {
        lows++;
        if (prev) falls++;
      }
      prev = v;
    }
    samples += 1000;
  }

  gpio_reset_pin((gpio_num_t)tx);
  gpio_reset_pin((gpio_num_t)rx);
  const bool restarted = begin(tx, rx);
  snprintf(out, outLen,
           "%s: GPIO%d (CRX) went low %lu times in %lu ms (low %.3f%% of the time)%s",
           falls ? "HEARD TRAFFIC" : "SILENT", rx, (unsigned long)falls, (unsigned long)ms,
           samples ? 100.0 * lows / samples : 0.0,
           restarted ? "" : "\nCAN driver failed to restart; reset the board");
}

void pingTest(uint32_t id, uint32_t ms, char* out, size_t outLen) {
  twai_status_info_t before;
  if (g_txPin < 0 || twai_get_status_info(&before) != ESP_OK) {
    snprintf(out, outLen, "CAN driver not running");
    return;
  }
  twai_message_t m = {};
  m.identifier = id;
  m.data_length_code = 8;
  for (int i = 0; i < 8; i++) m.data[i] = 0x55;
  if (twai_transmit(&m, pdMS_TO_TICKS(50)) != ESP_OK) {
    snprintf(out, outLen, "could not queue the frame (driver state: tx queue full or bus-off)");
    return;
  }
  const uint32_t start = millis();
  twai_status_info_t s = before;
  bool acked = false;
  while (millis() - start < ms) {
    delay(1);
    if (twai_get_status_info(&s) == ESP_OK && s.msgs_to_tx == 0) {
      acked = s.tx_failed_count == before.tx_failed_count;
      break;
    }
  }
  const uint32_t took = millis() - start;
  const unsigned errs = (unsigned)(s.bus_error_count - before.bus_error_count);
  if (acked) {
    snprintf(out, outLen, "ACKNOWLEDGED in %lu ms: another node heard frame %03X (%u bus errors first)",
             (unsigned long)took, (unsigned)id, errs);
    return;
  }
  // Abort the endless retransmission by restarting the driver.
  twai_stop();
  twai_driver_uninstall();
  const bool restarted = begin(g_txPin, g_rxPin);
  snprintf(out, outLen,
           "NOT ACKNOWLEDGED within %lu ms: no other node heard frame %03X (%u bus errors, tx_err=%u)%s",
           (unsigned long)ms, (unsigned)id, errs, (unsigned)s.tx_error_counter,
           restarted ? "" : "\nCAN driver failed to restart; reset the board");
}

void selfTest(char* out, size_t outLen) {
  if (g_txPin < 0) {
    snprintf(out, outLen, "CAN driver not started");
    return;
  }
  const int tx = g_txPin, rx = g_rxPin;
  twai_stop();
  twai_driver_uninstall();
  gpio_reset_pin((gpio_num_t)tx);
  gpio_reset_pin((gpio_num_t)rx);

  // Pad readback: drive the pin low and read the pad itself. If it stays high,
  // the pin is wired to something that drives it (a supply pin or an output).
  auto padFollowsLow = [](int pin) {
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT_OUTPUT);
    gpio_set_level((gpio_num_t)pin, 0);
    delayMicroseconds(20);
    const bool low = gpio_get_level((gpio_num_t)pin) == 0;
    gpio_set_level((gpio_num_t)pin, 1);
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
    return low;
  };
  const bool txDrivable = padFollowsLow(tx);
  const bool rxDrivable = padFollowsLow(rx);

  // TX with pull-down: high means something pulls or drives it up.
  pinMode(tx, INPUT_PULLDOWN);
  delay(2);
  const int txPd = digitalRead(tx);

  // RX idle: the transceiver's output should hold it high (bus recessive),
  // whichever internal pull is enabled.
  pinMode(tx, OUTPUT);
  digitalWrite(tx, HIGH);
  pinMode(rx, INPUT_PULLUP);
  delay(2);
  const int rxUp = digitalRead(rx);
  pinMode(rx, INPUT_PULLDOWN);
  delay(2);
  const int rxDown = digitalRead(rx);

  // Echo: a dominant bit sent on TX must come straight back on RX. Read RX with
  // the pull-up on: a floating RX keeps the charge from the pull-down test above
  // and would read low, faking an echo. A real transceiver output overrides the pull-up.
  pinMode(rx, INPUT_PULLUP);
  delay(1);
  digitalWrite(tx, LOW);
  delayMicroseconds(20);
  const bool echo = digitalRead(rx) == LOW;
  digitalWrite(tx, HIGH);

  // Reverse echo: if the wires are swapped at the transceiver, a pulse on the
  // RX pin comes back on the TX pin instead.
  bool reverseEcho = false;
  if (!echo) {
    pinMode(tx, INPUT_PULLUP);  // pull-up for the same reason: a floating TX mustn't fake it
    pinMode(rx, OUTPUT);
    digitalWrite(rx, HIGH);
    delay(1);
    digitalWrite(rx, LOW);
    delayMicroseconds(20);
    reverseEcho = digitalRead(tx) == LOW;
    digitalWrite(rx, HIGH);
    pinMode(rx, INPUT);
  }

  gpio_reset_pin((gpio_num_t)tx);
  gpio_reset_pin((gpio_num_t)rx);
  const bool restarted = begin(tx, rx);

  char msg[200];
  // A floating RX (follows whichever pull is on) means nothing drives it, so no
  // echo result can be trusted: report it first.
  if (rxUp && !rxDown)
    snprintf(msg, sizeof msg, "RX FLOATING: CRX isn't reaching GPIO%d, or the transceiver has no 3V3/GND", rx);
  else if (echo)
    snprintf(msg, sizeof msg, "OK: GPIO%d -> CTX and CRX -> GPIO%d work, the transceiver drives the bus", tx, rx);
  else if (reverseEcho)
    snprintf(msg, sizeof msg,
             "SWAPPED: GPIO%d is wired to CRX and GPIO%d to CTX. Swap the two wires so GPIO%d goes "
             "to CTX and GPIO%d to CRX", tx, rx, tx, rx);
  else if (!rxUp)
    snprintf(msg, sizeof msg, "RX STUCK LOW: bus held dominant (CANH/CANL short?) or transceiver output low");
  else
    snprintf(msg, sizeof msg,
             "NO ECHO: the transceiver isn't driving the bus. Check the GPIO%d -> CTX wire, the "
             "module's 3V3/GND, and that its Rs/standby pin isn't high", tx);
  snprintf(out, outLen,
           "%s\nGPIO%d can be driven low: %s. GPIO%d can be driven low: %s%s\n"
           "raw: tx_pulldown=%d rx_pullup=%d rx_pulldown=%d echo=%d reverse=%d",
           msg, tx, txDrivable ? "yes" : "NO, wired to a supply pin or an output", rx,
           rxDrivable ? "yes" : "no (normal if it's on CRX)",
           restarted ? "" : "\nCAN driver failed to restart; reset the board", txPd, rxUp, rxDown,
           echo, reverseEcho);
}

}  // namespace canbus
