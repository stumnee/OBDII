#include "isotp.h"

#include <string.h>

#include "can_bus.h"

namespace {

constexpr uint8_t kPad = 0x00;
constexpr uint32_t kPendingTimeoutMs = 5000;  // P2*max after a 0x78 reply
constexpr int kMaxPending = 10;

bool sendFrame(uint32_t id, int16_t ext, const uint8_t* bytes, size_t n) {
  CanFrame f{};
  f.id = id;
  f.len = 8;
  memset(f.data, kPad, sizeof f.data);
  size_t off = 0;
  if (ext >= 0) f.data[off++] = (uint8_t)ext;
  memcpy(f.data + off, bytes, n);
  return canbus::send(f);
}

}  // namespace

int isotpRequest(const IsoTpAddr& a, const uint8_t* req, size_t reqLen, uint8_t* resp,
                 size_t respMax, uint32_t timeoutMs) {
  const size_t txOff = a.txExt >= 0 ? 1 : 0;
  const size_t rxOff = a.rxExt >= 0 ? 1 : 0;
  if (!req || reqLen == 0 || reqLen > 7 - txOff) return ISOTP_ERR_ARGS;

  uint8_t sf[8];
  sf[0] = (uint8_t)reqLen;  // single frame PCI: 0x0L
  memcpy(sf + 1, req, reqLen);
  canbus::drain();
  if (!sendFrame(a.txId, a.txExt, sf, reqLen + 1)) return ISOTP_ERR_SEND;

  size_t expected = 0, got = 0;
  uint8_t seq = 1;
  int pendings = 0;
  uint32_t deadline = canbus::nowMs() + timeoutMs;
  CanFrame r;

  for (;;) {
    int32_t remaining = (int32_t)(deadline - canbus::nowMs());
    if (remaining <= 0) return ISOTP_ERR_TIMEOUT;
    if (!canbus::receive(r, (uint32_t)remaining)) continue;
    if (r.id != a.rxId || r.len <= rxOff + 1) continue;
    if (rxOff && r.data[0] != (uint8_t)a.rxExt) continue;

    const uint8_t* d = r.data + rxOff;
    const size_t dl = r.len - rxOff;

    switch (d[0] >> 4) {
      case 0x0: {  // single frame
        size_t n = d[0] & 0x0F;
        if (n == 0 || n > dl - 1) continue;
        if (n >= 3 && d[1] == 0x7F && d[2] == req[0] && d[3] == 0x78) {
          if (++pendings > kMaxPending) return ISOTP_ERR_TIMEOUT;
          deadline = canbus::nowMs() + kPendingTimeoutMs;
          continue;
        }
        if (n > respMax) return ISOTP_ERR_OVERFLOW;
        memcpy(resp, d + 1, n);
        return (int)n;
      }
      case 0x1: {  // first frame: 12-bit total length, then data
        expected = ((size_t)(d[0] & 0x0F) << 8) | d[1];
        if (expected > respMax) return ISOTP_ERR_OVERFLOW;
        got = dl - 2 < expected ? dl - 2 : expected;
        memcpy(resp, d + 2, got);
        seq = 1;
        // Flow control: continue to send, no block limit, no minimum gap.
        static const uint8_t fc[3] = {0x30, 0x00, 0x00};
        if (!sendFrame(a.txId, a.txExt, fc, sizeof fc)) return ISOTP_ERR_SEND;
        deadline = canbus::nowMs() + timeoutMs;
        continue;
      }
      case 0x2: {  // consecutive frame
        if (expected == 0) continue;
        if ((d[0] & 0x0F) != seq) return ISOTP_ERR_SEQUENCE;
        seq = (seq + 1) & 0x0F;
        size_t n = dl - 1;
        if (n > expected - got) n = expected - got;
        memcpy(resp + got, d + 1, n);
        got += n;
        if (got >= expected) return (int)got;
        deadline = canbus::nowMs() + timeoutMs;
        continue;
      }
      default:
        continue;
    }
  }
}
