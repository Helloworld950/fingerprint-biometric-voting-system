# Fingerprint-Based Biometric Voting System

A standalone, offline biometric electronic voting terminal built on the **ATmega328P (Arduino Uno R3)** and **R307S 500-dpi optical fingerprint sensor**. Designed to enforce one-person-one-vote authentication at the hardware edge within a 2 KB SRAM budget, with persistent EEPROM vote storage and full in-device administration.

## Key Features
- **7-Mode Finite State Machine (FSM):** Voting, Auto/Manual Sleep (60 s idle timeout), Poll-Ended Auto-Lock, Admin Menu (gated to Admin ID #1), Instant Results, In-Device Voter Enrollment (IDs #2–#127), and Two-Tier Protected Reset.
- **Low-SRAM Firmware Optimization:** Static UI/serial strings stored in Flash via `PROGMEM` (`F()`, `PSTR()`), zero `String` heap allocation, and bit-packed 128-voter ledgers (`hasVotedBits[16]`, `enrolledBits[16]`), reducing ledger SRAM from 256 B to 32 B (87.5% reduction) and total static SRAM from >82% to ~51.5%.
- **Power-Loss Resilient EEPROM Ledger:** Persists candidate tallies and voter flags across power cycles, protected by a 2-byte magic signature (`0x5650`) to prevent first-boot `0xFF` lockouts.
- **Anti-Fraud & Signal Conditioning:** 2-frame optical finger confirmation (90 ms spacing) with UART packet retry to eliminate phantom scans, plus 35 ms software button debouncing with simultaneous multi-press rejection.
- **Emergency Factory Wipe:** Serial Monitor command `WIPEALL` (9600 baud) clears all templates and EEPROM records and forces fresh Admin #1 enrollment.

## Hardware Components
| Component | Specification | Qty |
| :--- | :--- | :---: |
| Microcontroller | Arduino Uno R3 DIP (ATmega328P, 16 MHz, 32 KB Flash, 2 KB SRAM, 1 KB EEPROM) | 1 |
| Biometric Sensor | R307S 500-DPI Optical Fingerprint Module (TTL UART, 57600 bps) | 1 |
| Display | 16×2 Alphanumeric LCD + PCF8574 I2C Backpack (`0x27` / `0x3F` auto-scan) | 1 |
| User Input | 6×6 mm Tactile Push Buttons (Active-LOW, `INPUT_PULLUP`) | 3 |
| Audio Feedback | 10 mm 5V Piezo Buzzer | 1 |
| Prototyping | 840-Point Breadboard, Jumper Wires, USB-B Cable / 9V Supply | 1 set |

## Hardware & Circuit Schematic

![hardware implementation](hardware_implementation.jpeg)

![schematics](schematics.png)

## Pin Mapping (Arduino Uno R3)
| Arduino Pin | Connected Module | Signal / Function |
| :--- | :--- | :--- |
| `D2` | R307S TXD (Green) | SoftwareSerial RX (57600 bps) |
| `D3` | R307S RXD (Yellow) | SoftwareSerial TX (57600 bps) |
| `D8` | Push Button A | Candidate A / Admin Menu A (`INPUT_PULLUP`) |
| `D9` | Push Button B | Candidate B / Admin Menu B (`INPUT_PULLUP`) |
| `D10` | Push Button C | Candidate C / Menu C / Hold >900 ms to Exit (`INPUT_PULLUP`) |
| `D11` | Piezo Buzzer (+) | Acoustic feedback (`tone()`) |
| `A4` / `A5` | PCF8574 I2C LCD | Hardware I2C `SDA` / `SCL` |
| `5V` / `GND` | Common Rails | +5V DC Power & Ground (R307S `TOUCH` & `3.3V` left NC) |

## Libraries Required
- `Wire.h`, `SoftwareSerial.h`, `EEPROM.h` (Arduino AVR Core)
- `LiquidCrystal_I2C` (Frank de Brabander)
- `Adafruit_Fingerprint` (v2.1.4, Adafruit)

## Setup & Usage
1. Wire the components according to the pin mapping table above.
2. Install the required libraries in **Arduino IDE 2** and flash `biometric_voting_system.ino` to an Arduino Uno R3.
3. On first boot (or after sending `WIPEALL` at 9600 baud), follow the LCD prompt to enroll **Admin ID #1** (2-step fingerprint capture).
4. Scan **Admin ID #1** during Voting Mode to open the Admin Menu:
   - **Button A:** View live results and leading candidate.
   - **Button B:** Enroll new voters (auto-assigned IDs `#2`–`#127`).
   - **Button C (Tap):** Two-tier reset (`A`: clear votes only, `B`: clear votes + voter templates while keeping Admin #1).
   - **Button C (Hold >900 ms):** Exit back to Voting Mode.

## Verification Summary
Validated across 10 functional test cases (`TC-01` to `TC-10`, **10/10 PASS**), covering fresh-EEPROM magic-byte initialization, in-device enrollment, valid vote logging, duplicate-vote lockout, unregistered finger rejection, simultaneous keypress rejection, admin tally view, 60 s auto-sleep/wake, automatic poll-end lockout, and Admin-preserved reset.

## Authors
- **Mohit Raj** — B.E. ECE, UIET, Panjab University, Chandigarh
- **Kartikey** — B.E. ECE, UIET, Panjab University, Chandigarh
