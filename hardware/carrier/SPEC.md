# Sigil Carrier: board spec (draft 0.1, 2026-11-16)

One board with a core slot and 12 node slots. The nodes are Seeed XIAO ESP32-C5 boards that
talk to the core over SPI wires, so the cluster sends nothing over the air and the nodes only
listen. It runs on USB-C or a battery, works on its own, and has a breakout header for a
Cerberus (463n7) later.

Status: a draft for discussion, not a finished schematic. Check everything marked VERIFY
against the Seeed datasheets and footprints, and on a jumper-wire prototype, before layout.

## 1. Block diagram

```
 USB-C (5V, PD optional) ─┐
 1S Li-ion ── charger/boost SoC ── 5V rail (3A+) ──┬── core slot 5V
                                                   ├── node slots 1..12 5V
                                                   └── Cerberus header 5V (out)
 VBAT ── divider ── core D5 (ADC)

             ┌──────────── core slot: XIAO ESP32-S3 + Wio-SX1262 (LoRa, on its B2B) ─────────┐
             │ D8 SCK ─┬──────────────────────────────────────────── all node D8 (SCK)          │
             │ D10 MOSI┼──────────────────────────────────────────── all node D10 (MOSI)        │
             │ D9 MISO ┼── 74HC4067 common  ◄── node n D9 (MISO), n = 1..12 on channels 0..11   │
             │ D0..D3 ─┴── A0..A3 of 74HC154 and S0..S3 of 74HC4067                             │
             │ D4 ──────── /E of 74HC154 and 74HC4067 (high = bus idle, LoRa may use SPI)       │
             │ D6/D7 ───── UART1 ── Cerberus header (GPS / control link)                         │
             │ D5 ──────── VBAT sense                                                            │
             └─────────────────────────────────────────────────────────────────────────────────┘
 74HC154 /Y0../Y11 ── node 1..12 CS (D1)          /Y12../Y15 spare (/Y15 to the Cerberus header)
```

## 2. Why these choices

- Wired instead of ESP-NOW: the same cluster messages as today travel on traces, so the
  boards never transmit to each other, a sniffer sees nothing, and the links never compete
  with the scanning for a channel.
- SPI with a decoder and a mux: the slot a node sits in *is* its address (the decoder line
  that selects it), so there are no ID straps, no pairing, and no strapping-pin risk. The
  74HC4067 returns only the selected node's MISO, so it does not matter whether an idle ESP32
  SPI slave releases its MISO pin (VERIFY on the prototype; if it does, the mux could go).
  Disabling the decoder and mux (D4 high) frees the shared SPI lines for the LoRa radio.
- LoRa on the core: the Wio-SX1262 for XIAO ESP32-S3 plugs into the S3's underside
  board-to-board connector and shares the S3's SPI pins (Meshtastic `seeed_xiao_s3` variant:
  SCK 7, MISO 8, MOSI 9, CS 41, RESET 42, BUSY 40, DIO1 39, RXEN 38, DIO2 RF switch, TCXO
  1.8 V). A LoRa XIAO in a *node* slot would clash: its D8-D10 would be busy as the radio's
  SPI master. sigil-sense's `lora.c` / `sx1262.c` already drive this radio (T-Deck).
- Polling, with no interrupt lines: the core asks each slot in turn, for example every 50 ms.
  At wardriving rates (about 75 rows/s *in total* on the 11-15 drive) a 4 MHz bus is over 95%
  idle.

## 3. Core slot: XIAO ESP32-S3 (+ Wio-SX1262 on its B2B)

| XIAO pin | S3 GPIO | Use |
|---|---|---|
| D0 | 1 | bus address A0 (74HC154 A0, 74HC4067 S0) |
| D1 | 2 | bus address A1 |
| D2 | 3 | bus address A2 (GPIO3 is a strapping pin: JTAG source; VERIFY it is safe as an output after boot) |
| D3 | 4 | bus address A3 |
| D4 | 5 | bus enable, active low (74HC154 /E1+/E2, 74HC4067 /E); pull-up to 3V3 so the bus is idle at reset |
| D5 | 6 | VBAT sense (divider, e.g. 220k/100k, plus 100 nF) |
| D6 | 43 | UART1 TX to the Cerberus header |
| D7 | 44 | UART1 RX from the Cerberus header |
| D8 | 7 | SPI SCK (node bus and LoRa) |
| D9 | 8 | SPI MISO (74HC4067 common and LoRa) |
| D10 | 9 | SPI MOSI (node bus and LoRa) |
| 5V | - | from the 5V rail |
| GND | - | ground |

- Every header pin of a base XIAO S3 is used. A XIAO ESP32-S3 Plus fits the same slot and adds
  D11-D19, but D11-D15 (GPIO 38-42) are the Wio-SX1262's lines, so leave those unconnected on
  the carrier when a Wio is fitted.
- No GPS and no SD on the carrier (decision 2026-11-16). GPS comes from (a) the Cerberus over
  UART1, (b) a phone over Bluetooth (it pushes `fix` lines, already in sigil-sense), or
  (c) a node with a GPS module on its GPS header (section 4).
- The core keeps the session log in its flash/PSRAM and hands it to the Cerberus or a phone;
  an SD card can come from the Cerberus. (Open question: add a microSD footprint on the spare
  decoder output /Y12 + MISO mux channel 12? It costs no extra core pins.)

## 4. Node slots 1..12: XIAO ESP32-C5

| XIAO pin | C5 GPIO | Use |
|---|---|---|
| D1 | 0 | SPI CS in, from 74HC154 /Yn-1 (VERIFY GPIO0 is not a C5 strapping pin) |
| D8 | 8 | SPI SCK in |
| D9 | 9 | SPI MISO out, to 74HC4067 channel n-1 |
| D10 | 10 | SPI MOSI in |
| D6 / D7 | 11 / 12 | UART to the slot's GPS header (slots 1 and 2 only) |
| 5V | - | from the 5V rail |
| GND | - | ground |
| D0, D2, D3, D4, D5 | 1, 25, 7, 23, 24 | not connected (D2/D3 = GPIO25/GPIO7: avoid, possible strapping pins; VERIFY) |

- GPS header (slots 1 and 2): 4-pin JST-SH 1.0 mm, 3V3 / GND / TX (node D6) / RX
  (node D7). A node with a GPS module answers the core's poll with its fixes; the core
  stamps every capture with them, exactly as an ESP-NOW core does today.
- Antennas: each XIAO C5 has a U.FL. Route a pigtail to an edge SMA/RP-SMA per slot, as Packet
  Hog does, with dual-band 2.4/5 GHz antennas.
- Footprint: two 1x7 female headers, 2.54 mm pitch, rows 15.24 mm apart (VERIFY against
  Seeed's KiCad XIAO footprint). Module 21 x 17.8 mm; leave >= 3 mm between modules for air.
- Each slot: 10 uF + 100 nF at its 5V pin; a red/green LED is not needed (the XIAO has its own
  user LED on GPIO27).

## 5. Bus protocol (firmware, sigil-sense)

- SPI mode 0, 4 MHz to start (raise it after testing), fixed 256-byte full-duplex frames.
- Core to node: `CMD` frame = the existing cluster_proto framing (`'S','G',ver,type`):
  POLL, ASSIGN (channel plan), FIX (time + position for the nodes), SILENT on/off, ROLE.
- Node to core, in the same transfer, its next queued frame: DATA (batched capture records,
  as over ESP-NOW today), DETECT (anti-surveillance hits), FIX (from its own GPS), or IDLE.
- The node keeps one slave transaction queued at all times (ESP-IDF `spi_slave`), refilled
  after each one; the core polls the 12 slots round robin and skips empty slots after a few
  IDLE-less polls.
- RF-silent mode: on a wired cluster the nodes stop BLE advertising and never use
  ESP-NOW. Only the core may advertise (for a phone) or transmit LoRa, and the core
  can be set silent too.

## 6. Power

| Load | Typical | Peak |
|---|---|---|
| 12 x XIAO C5 receiving (Wi-Fi promiscuous + BLE scan) | ~12 x 110 mA = 1.3 A | ~1.8 A |
| Core XIAO S3 (Wi-Fi/BLE + bus) | 120 mA | 300 mA |
| Wio-SX1262 receiving / transmitting at +20 dBm | 6 mA / - | 120 mA |
| Logic (74HC154, 74HC4067), LEDs | <10 mA | |
| Total at 5V (XIAO LDOs drop to 3V3 on each module) | ~1.5 A | ~2.3 A |

(VERIFY on hardware: measure one XIAO C5 running sigil-sense node firmware.)

- Input: USB-C, 5V/3A (5.1k CC pull-downs; PD optional).
- Battery: 1S Li-ion (for example 2 x 18650 in parallel, or a 5-10 Ah pouch) through a
  power-bank SoC that charges from USB-C and boosts to 5V at 3A or more with pass-through
  (IP5328P class, or a BQ25895 charger + TPS61088 boost). Power switch on the 5V rail.
  Runtime estimate: 2 x 3000 mAh (22 Wh) / ~9 W at the battery = about 2-2.5 hours.
- PTC fuse 3A on the input; widen 5V traces (>= 1 mm, Packet Hog learned this) or use a pour.
- Back-feeding: don't connect the XIAO BAT pads; each module is powered from its 5V pin only.
  Plugging a USB cable into a node while the board is powered should be fine, since the XIAO
  has a diode on VBUS (VERIFY).

## 7. Cerberus header (2x5, 2.54 mm)

5V (out), GND, 3V3, UART TX (core D6), UART RX (core D7), SPI SCK, MOSI, MISO, /Y15 (a spare
bus select), GND. The pin order waits for the Cerberus expansion pinout (it is due soon). The
Cerberus (S3 UI + C5 radio) would either link to the core over UART (GPS, display, control,
SD) or later become the bus master itself.

## 8. Bring-up plan (no PCB needed)

1. Flash one XIAO C5 with the `xiao-c5-node` profile; check it scans and joins an existing
   Sigil core over ESP-NOW (works in the Packet Hog today).
2. Jumper-wire prototype: one XIAO S3 (or any Sigil board) as SPI master, two XIAO C5 as
   slaves with separate CS wires. Prove the frames and the polling rate, and check whether an
   idle C5 releases MISO, which decides whether the 74HC4067 is needed.
3. Add the 74HC154/74HC4067 on a breadboard with 3-4 nodes; measure current per node.
4. Then lay out the PCB.

## 9. Open questions

- Cerberus expansion header pinout and current budget (when it arrives).
- microSD on the carrier (free: a spare decoder output and a mux channel)?
- Node count per side and board size: 12 slots in 3 x 4 or 2 x 6, antenna edge placement.
- Enclosure and cooling (Packet Hog nodes measured 39-43 C in a closed case: fine).
