#pragma once

// ESP32 -> SN65HVD230 transceiver. GPIO21/22 are used because they stay quiet
// during boot (GPIO5, common in tutorials, toggles at reset and can put
// garbage on the car's bus).
#define CAN_TX_PIN 21  // -> transceiver CTX / D
#define CAN_RX_PIN 22  // <- transceiver CRX / R

// Wi-Fi access point the scanner creates. Browse to http://192.168.4.1
#define WIFI_SSID "OBD-Scanner"
#define WIFI_PASS "toyota-obd"  // WPA2 needs at least 8 characters

#define SERIAL_BAUD 115200

// Bluetooth LE name and pairing PIN for the Android app. The phone asks for the
// PIN once, then remembers the scanner. Change it before using this in a car:
// anyone who knows it can read and clear trouble codes.
#define BLE_NAME "OBD-Scanner"
#define BLE_PASSKEY 482913  // 6 digits
