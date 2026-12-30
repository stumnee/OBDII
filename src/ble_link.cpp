#include "ble_link.h"

#include <NimBLEDevice.h>

namespace ble {
namespace {

NimBLEServer* g_srv = nullptr;
NimBLECharacteristic* g_resp = nullptr;
uint32_t g_passkey = 0;
volatile uint16_t g_conn = BLE_HS_CONN_HANDLE_NONE;

// One request slot, filled on the BLE task and emptied in loop().
portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
char g_req[96];
volatile bool g_reqReady = false;

class ServerCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer*, NimBLEConnInfo& info) override {
    g_conn = info.getConnHandle();
    Serial.println("Bluetooth: app connected");
  }
  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int reason) override {
    g_conn = BLE_HS_CONN_HANDLE_NONE;
    Serial.printf("Bluetooth: app disconnected (reason %d)\n", reason);
  }
  uint32_t onPassKeyDisplay() override { return g_passkey; }
  void onAuthenticationComplete(NimBLEConnInfo& info) override {
    if (!info.isEncrypted()) {
      Serial.println("Bluetooth: pairing failed, dropping the link");
      NimBLEDevice::getServer()->disconnect(info.getConnHandle());
    }
  }
};

class RequestCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
    std::string v = c->getValue();
    portENTER_CRITICAL(&g_mux);
    size_t n = v.size() < sizeof g_req - 1 ? v.size() : sizeof g_req - 1;
    memcpy(g_req, v.data(), n);
    g_req[n] = 0;
    g_reqReady = true;
    portEXIT_CRITICAL(&g_mux);
  }
};

}  // namespace

void begin(const char* name, uint32_t passkey) {
  g_passkey = passkey;
  NimBLEDevice::init(name);
  NimBLEDevice::setMTU(247);
  // Bonded, MITM-protected pairing with a PIN shown by "the display" (the PIN
  // is fixed in config.h), so only someone who knows it can send commands.
  NimBLEDevice::setSecurityAuth(true, true, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
  NimBLEDevice::setSecurityPasskey(passkey);

  g_srv = NimBLEDevice::createServer();
  g_srv->setCallbacks(new ServerCb());
  g_srv->advertiseOnDisconnect(true);

  NimBLEService* svc = g_srv->createService(BLE_SERVICE_UUID);
  NimBLECharacteristic* req = svc->createCharacteristic(
      BLE_REQUEST_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN);
  req->setCallbacks(new RequestCb());
  g_resp = svc->createCharacteristic(BLE_RESPONSE_UUID, NIMBLE_PROPERTY::NOTIFY);

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->addServiceUUID(BLE_SERVICE_UUID);
  adv->setName(name);
  adv->enableScanResponse(true);
  adv->start();
}

bool takeRequest(String* out) {
  if (!g_reqReady) return false;
  portENTER_CRITICAL(&g_mux);
  String r = g_req;
  g_reqReady = false;
  portEXIT_CRITICAL(&g_mux);
  *out = r;
  return true;
}

bool connected() { return g_conn != BLE_HS_CONN_HANDLE_NONE; }

void sendResponse(const String& json) {
  const uint16_t conn = g_conn;
  if (conn == BLE_HS_CONN_HANDLE_NONE || !g_resp) return;
  const size_t mtu = g_srv->getPeerMTU(conn);
  const size_t chunk = (mtu > 23 ? mtu : 23) - 4;  // 3 bytes ATT header + 1 flag byte
  uint8_t buf[256];
  const size_t len = json.length();
  size_t off = 0;
  do {
    size_t n = len - off < chunk ? len - off : chunk;
    if (n > sizeof buf - 1) n = sizeof buf - 1;
    buf[0] = off + n < len ? 0x01 : 0x00;
    memcpy(buf + 1, json.c_str() + off, n);
    // notify() fails when the stack is out of buffers; wait for it to drain.
    int tries = 0;
    while (!g_resp->notify(buf, n + 1, conn)) {
      if (g_conn != conn || ++tries > 200) return;
      delay(5);
    }
    off += n;
  } while (off < len);
}

}  // namespace ble
