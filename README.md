# Standalone OBD2 / Toyota scanner (ESP32)

Plugs into the OBD2 port, creates its own Wi-Fi network, and serves a phone-friendly
page that reads generic OBD2 codes, Toyota enhanced codes (ABS, airbag, body,
hybrid…), live data and VIN. Also has a USB serial console.

## Parts

| Part | Notes |
|---|---|
| ESP32 DevKit (ESP32-WROOM-32) | Classic ESP32 has a built-in CAN controller (TWAI) |
| SN65HVD230 CAN transceiver module | 3.3 V transceiver, matches ESP32 logic levels |
| Buck converter, ≥ 36 V input (e.g. LM2596 module) | Set output to **5.0 V before** connecting the ESP32 |
| 1 A fuse (blade or polyfuse) | On the +12 V line |
| SS34 (or similar) Schottky diode | Reverse-polarity protection |
| SMBJ18A TVS diode | Clamps voltage spikes on the car's 12 V line |
| OBD2 male plug / pigtail cable | |

## Wiring

```
OBD2 port                       Protection / power                 ESP32 DevKit
─────────                       ──────────────────                 ────────────
pin 16  +12V (always on) ─ fuse ─ SS34 ─┬─ buck IN+   buck OUT+ ── 5V (VIN)
                                        └─ SMBJ18A ─┐
pin 4   chassis GND ─┬──────────────────────────────┴─ buck IN-   buck OUT- ── GND
pin 5   signal GND  ─┘

                                SN65HVD230
pin 6   CAN-H ───────────────── CANH          3V3 ──────────────── 3V3
pin 14  CAN-L ───────────────── CANL          GND ──────────────── GND
                                CTX (D) ───────────────────────── GPIO21
                                CRX (R) ───────────────────────── GPIO22
```

Important:
- **Remove the 120 Ω termination resistor** on the SN65HVD230 module if it has one
  (measure CANH–CANL on the unpowered module; ~120 Ω means it's fitted, usually
  marked R2/"121"). The car's bus is already terminated.
- **Don't connect USB and the car supply at the same time** unless you've checked
  your DevKit has a diode on USB 5 V. For desk debugging with USB, unplug the buck output.
- Pin 16 is always on, and the scanner draws ~100 mA with Wi-Fi running. Unplug it when you're not using it.
- Pins are set in `include/config.h`. GPIO21/22 are used because GPIO5 glitches at boot.

## Build and flash

```bash
pio run -t upload                # build + flash the scanner
pio device monitor               # serial console, 115200 baud
pio run -e fake_ecu -t upload    # flash the fake Toyota onto a second ESP32 (bench test)
```

## Bench test with a fake ECU

A second ESP32 + SN65HVD230 pretends to be a Toyota, so you can test the scanner on
your desk. Wiring is sheet 2 of `docs/schematics.html`: same pins as the scanner,
CAN-H to CAN-H, CAN-L to CAN-L, common ground, and **keep both 120 Ω resistors fitted**.

1. Flash it with `pio run -e fake_ecu -t upload` and open its serial console (115200 baud).
2. Use the scanner as normal. It should find:

| Module | Address | Codes |
|---|---|---|
| Engine | 7E0 | P0301, P1349, P0171 (OBD2 mode 03, and UDS) |
| Hybrid | 7E2 | none; refuses to clear |
| ABS / VSC | 7B0 | C1241, after a "response pending" delay (KWP2000) |
| Airbag | 780 | B0100 active, U0100-87 pending. A third record is "test not completed" and is correctly hidden |
| Body | 750:40 | B1123, found by **Scan body modules** |

Plus VIN `JTDKN3DU5A0123456` and live data that follows a 40 s drive cycle. Clearing
really clears (except the hybrid), and `reset` on the fake ECU brings the codes back.

Fake-ECU console commands: `list`, `live`, `add <ecu> <code> [status]`, `del`,
`clear [ecu]`, `ecu <ecu> on|off`, `slow <ecu> <ms>`, `set <name> <value>`,
`anim on|off`, `vin`, `log on|off`, `reset`, `status`. Type `help` for details.

The host tests run the scanner code against this same simulated car on the PC.

## Use

1. Turn the ignition on (engine off is fine), then plug in the scanner.
2. Join Wi-Fi **OBD-Scanner** (password `toyota-obd`) and open **http://192.168.4.1**.
3. **Scan modules** → **Read codes**. Codes are grouped by module:
   - *OBD2 stored/pending/permanent*: generic emissions codes (mode 03/07/0A).
   - *(enhanced)*: Toyota module codes. The protocol is detected per module
     (UDS `19 02` → KWP `13` → KWP `18`).
4. **Scan body modules** probes the 256 sub-addresses behind the 0x750 gateway
   (≈20 s) and adds any that answer.

Serial console commands: `help`, `scan`, `scanbody`, `dtc`, `clear`, `live`, `vin`,
`readiness`, `tpms`, `raw <tx[:ext]> <hex>`, `status`.

**Tire pressures (`tpms`, `/api/tpms`)** come from the Toyota TPMS module behind the
body gateway: request `21 30` to `750` with extended address `2A`, one byte per tire,
bar = raw × 0.011859 + 0.35653. That recipe is community-sourced (worked out on a
Prius), not from Toyota documentation: other models may use another address or
request, and which byte is which wheel isn't confirmed. Check one tire with a gauge.

**Readiness (`readiness`, `/api/readiness`)** decodes mode 01 PID 01: check-engine
light, stored-code count, and which emissions monitors have finished their self-test.

### Android app (Bluetooth)

`android/` is a Kotlin / Jetpack Compose app that talks to the scanner over
Bluetooth LE: dashboard (VIN, speed, RPM, coolant, voltage, fuel, load,
throttle), every live value the car supports (metric or imperial), trouble codes
from all modules with plain-language hints for generic codes, clearing codes,
and the module scan. Android 8.0 or newer with Bluetooth LE.

1. Install `android/dist/obd-scanner-debug.apk` (allow installs from unknown sources),
   or open `android/` in Android Studio.
2. **Find scanner** → tap **OBD-Scanner** → enter the pairing PIN when Android asks:
   `BLE_PASSKEY` in `include/config.h` (482913 unless changed). Change it before
   using the scanner in a car: anyone with the PIN can read and clear codes.

The Bluetooth link (`src/ble_link.h`) is one GATT service: the app writes
`<id> <command>` (`scan`, `scanbody`, `dtcs`, `clear`, `live`, `vin`, `status`,
`readiness`, `tpms`, `panels`) and
the scanner notifies `{"id":<id>,"data":<reply>}` in chunks, each prefixed by one
flag byte (1 = more follows, 0 = last). The replies are the same JSON as `/api/...`.
`raw` isn't offered over Bluetooth.

The app shows what the firmware sends, so new readings need only a firmware update:
- **Live data** lists every value in `/api/live`; values with `"dash":true` (the
  `dash` flag in `obd.cpp`'s PID table) become dashboard tiles.
- **Panels** (`panels`, `/api/panels`, built in `main.cpp`) are blocks of rows:
  `{"id","title","note","error","items":[{"name","value","unit","v","warn"}]}`. Tire
  pressure and readiness are panels; add another `...Panel()` function to
  `replyPanels()` and the app draws it. Rows with `v` and a known unit (`km/h`, `°C`,
  `kPa`, `bar`, `km`, `L/h`, `L`, `g/s`) convert to imperial; `warn` highlights a row.

Build from the command line (JDK 17 and the Android SDK; set `sdk.dir` in
`android/local.properties`): `cd android && ./gradlew testDebugUnitTest assembleDebug`.
Gradle can't lock files on an SMB share, so on a network folder build from a local copy.

## Code layout

| File | Layer |
|---|---|
| `src/can_bus_esp32.cpp` | TWAI driver: 500 kbit/s, hardware filter 0x700–0x7FF, bus-off recovery |
| `src/isotp.cpp` | ISO-TP: single/multi-frame, flow control, extended addressing, `7F xx 78` pending |
| `src/obd.cpp` | OBD2 modes 01/03/04/07/09/0A, UDS/KWP DTC read & clear, DTC decoding, PIDs |
| `src/main.cpp` | Module scan, JSON replies for the web API and Bluetooth, serial console |
| `src/ble_link.cpp` | Bluetooth LE service for the Android app (NimBLE, PIN pairing) |
| `src/web_ui.h` | The web page |
| `src/fake_ecu/vehicle_sim.cpp` | Simulated Toyota: ECUs, codes, live data, ISO-TP (shared by the fake ECU and the host tests) |
| `src/fake_ecu/main.cpp` | Fake-ECU firmware: TWAI + serial console |
| `android/` | Android app: BLE client (`ble/`), reply parsing (`data/`), screens (`ui/`) |
| `host_test/` | Tests for the protocol layers against the simulated car, run on the PC |

Run the host tests (no hardware needed): `./host_test/run.sh`

## Safety

- Reading (`01`, `03`, `07`, `09`, `0A`, `13`, `18`, `19`, `3E`) is harmless.
- **Clear codes** also resets emissions readiness monitors. Use it with the engine off.
- The raw request box can send anything. Avoid `10` (session), `11` (reset), `27`
  (security), `2E` (write), `31` (routines) and `34`–`37` (flashing) unless you know
  exactly what the module does, and never while driving.
- The module list in `main.cpp` holds common Toyota addresses. Some models differ,
  and the scan only reports what answers.

## Troubleshooting

- `status` shows `BUS-OFF` or a rising `tx_err`: CAN-H and CAN-L are swapped, the ground is
  missing, or the ignition is off.
- `selftest` (scanner and fake-ECU consoles) checks the transceiver wiring: whether RX is
  driven, whether a pulse on TX comes back on RX, and whether CTX/CRX are swapped. On the
  car it causes one harmless error frame; use it on the bench.
- No modules answer: some older Toyotas (before about 2005) use K-line (pin 7), not CAN.
  That needs an L9637D transceiver and a different driver.
