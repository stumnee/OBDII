# Bill of materials

Classic **ESP32** (not S2/S3/C3) is required: Android apps need classic Bluetooth
for ELM327 emulation. Prices are rough USD estimates.

## 1. Core electronics

| Part | Qty | Purpose | ~Price |
|---|---|---|---|
| **ESP32-WROOM-32 DevKit** (ESP32-DevKitC or clone) | 2 | Scanner + spare / fake car for bench testing | $5 ea |
| **SN65HVD230 CAN transceiver module** | 2–3 | Works with the current firmware; cheap spares | $2 ea |
| **OBD2 male plug → open-end pigtail cable** | 1 | Easy wiring for testing | $5 |

## 2. Power and protection

| Part | Qty | Purpose | ~Price |
|---|---|---|---|
| **Pololu D36V6F5** 5 V buck converter (4–50 V input) | 1 | Plenty of headroom for voltage spikes, low idle current | ~$6 |
| *or* MP1584 buck module (budget) | 1 | Cheaper, but only 28 V max input, so less margin | $1 |
| **Bourns MF-R050** resettable fuse (0.5 A hold, 60 V) | 2 | Overcurrent protection that resets itself | $0.50 |
| **1N5819** Schottky diode | 3 | Reverse-polarity protection | $0.20 |
| **P6KE22A** TVS diode (through-hole) *or* SMBJ18A (SMD) | 2 | Clamps voltage spikes on the 12 V line | $0.50 |
| 100 µF 35 V electrolytic capacitor | 2 | Buck converter input smoothing | $0.20 |

## 3. Low-power and battery-voltage parts (sleep mode, `ATRV`)

| Part | Qty | Purpose |
|---|---|---|
| **MCP2562-E/P** CAN transceiver (DIP-8) | 2 | Final-build transceiver: µA standby and still wakes on CAN traffic. Check stock for the DIP (`-E/P`) version |
| **470 kΩ + 68 kΩ** resistors, 1% | 2 ea | Battery voltage divider (15 V → ~1.9 V at the ESP32 input), ~25 µA draw |
| 10 kΩ resistor | 4 | Pull-up that holds the transceiver in standby while the ESP32 sleeps |
| 100 nF ceramic capacitor | 10 | Decoupling and smoothing for the voltage reading |
| *Optional:* **FireBeetle ESP32** (DFRobot DFR0478) or Lolin D32 | 1 | Low-power board, ~10–100 µA asleep vs 10+ mA for a DevKit (or remove the DevKit's power LED) |

A resistor + ceramic capacitor assortment kit (~$10) covers the passives with spares.

## 4. Build materials

| Part | Qty |
|---|---|
| Breadboard + Dupont jumper wires (M-M, M-F) | 1 set |
| Perfboard / protoboard, 5×7 cm | 2–3 |
| Female pin headers (so the ESP32 plugs in) | 2 strips |
| 2-pin screw terminals | 3 |
| 22 AWG hookup wire, heat-shrink tubing | some |
| Small ABS project box (~70×45×25 mm) *or* "OBD2 male connector with housing" DIY shell | 1 |
| **120 Ω resistor**, for **bench only** (terminates both ends of a two-ESP32 bus; never use on the car) | 2 |

## 5. Tools

| Tool | Why |
|---|---|
| Soldering iron + solder | Required |
| **Multimeter** | Required: set the buck output to 5.0 V before connecting anything, check modules for a 120 Ω resistor, measure sleep current |
| USB **data** cable matching your board (micro-USB / USB-C) | Some cables are power-only and won't flash |
| *Optional:* 24 MHz USB logic analyzer (~$10) + PulseView | Decodes CAN frames on screen |
| *Optional:* 12 V bench supply | Power the build at your desk exactly as the car would |

## Where to buy

- **AliExpress:** cheapest for boards, modules and cables (2–4 weeks).
- **Amazon:** fast; dev boards, cables, assortment kits.
- **DigiKey / Mouser / LCSC:** MCP2562, Pololu regulator, fuses, TVS, diodes.

**Total: about $40–60** including spares and a second ESP32.

## Build stages

1. **Bench test:** 2× ESP32 + 2× SN65HVD230 + 120 Ω at each end; one ESP32 runs a fake-Toyota firmware.
2. **First car test:** OBD pigtail, scanner powered from laptop USB.
3. **Final build:** MCP2562, protected 12 V supply, battery voltage sense, sleep mode, enclosure.
