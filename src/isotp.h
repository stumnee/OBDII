#pragma once
// ISO 15765-2 (ISO-TP) request/response over CAN, tester side.
// Requests are single-frame (<= 7 bytes, 6 with extended addressing);
// responses may be multi-frame (up to 4095 bytes).
#include <stddef.h>
#include <stdint.h>

struct IsoTpAddr {
  uint32_t txId;       // tester -> ECU
  uint32_t rxId;       // ECU -> tester
  int16_t txExt = -1;  // extended-addressing byte before the PCI, -1 = normal addressing
  int16_t rxExt = -1;
};

enum : int {
  ISOTP_ERR_TIMEOUT = -1,
  ISOTP_ERR_ARGS = -2,
  ISOTP_ERR_OVERFLOW = -3,
  ISOTP_ERR_SEQUENCE = -4,
  ISOTP_ERR_SEND = -5,
};

// Sends `req` and waits for the reply. Handles flow control and the UDS/KWP
// "response pending" (7F xx 78) reply. Returns the response length or a
// negative ISOTP_ERR_* code.
int isotpRequest(const IsoTpAddr& a, const uint8_t* req, size_t reqLen, uint8_t* resp,
                 size_t respMax, uint32_t timeoutMs = 1000);
