// Bluetooth LE link to the Android app.
//
// One GATT service with two characteristics:
//   request  (write, needs a paired + encrypted link): "<id> <command>"
//   response (notify): the reply JSON, split into chunks. Each notification is
//            one flag byte (0x01 = more chunks follow, 0x00 = last chunk) plus
//            up to MTU-4 bytes of JSON.
// Pairing uses a fixed 6-digit PIN that the phone asks for once.
#pragma once

#include <Arduino.h>

#define BLE_SERVICE_UUID "7be0ac72-6412-4d96-b64e-cc724dec952d"
#define BLE_REQUEST_UUID "7be0ac73-6412-4d96-b64e-cc724dec952d"
#define BLE_RESPONSE_UUID "7be0ac74-6412-4d96-b64e-cc724dec952d"

namespace ble {

void begin(const char* name, uint32_t passkey);

// The latest request written by the app, if one is waiting. Call from loop():
// the diagnostics it runs can take seconds and must not run on the BLE task.
bool takeRequest(String* out);

// Sends a reply to the connected app. Does nothing if no app is subscribed.
void sendResponse(const String& json);

bool connected();

}  // namespace ble
