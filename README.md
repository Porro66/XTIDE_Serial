# XTIDE Serial Drive Server (NodeMCU ESP8266)

A standalone, Gotek-style **XTIDE Universal BIOS (XUB) Serial Drive Server** built on a NodeMCU (ESP8266), MAX232 RS-232 transceiver (powered at 5 V via `VU`), MicroSD card module (powered at 3.3 V via `3V3`), I2C OLED display, and rotary encoder. It emulates a host PC running `SerDrive.exe` at up to **115,200 bps** (~10.5 KB/s raw, ~9.7 KB/s FAT16 file throughput), allowing vintage PCs to mount, boot, and write to flat disk/floppy images (`.img` / `.ima` / `.dsk`) over a serial COM port.

---

## 1. Key Firmware Features

* **100% XUB `SerialServer.asm` Wire-Compatible:** Supports F6-compatible baud rates (`9600`, `28800`, `57600`, `115200` bps), CHS & LBA28 addressing, automatic floppy geometry detection (`160 KB` to `2.88 MB`), and multi-sector read/write handshakes.
* **Bootable Floppy-as-HDD Emulation (Virtual MBR + RAM VBR Patching):** Presents standard floppy images (`160 KB`–`2.88 MB`) to XUB as partitioned fixed disks by synthesizing a 1-sector MBR at LBA 0 in RAM and patching the Volume Boot Record (now at LBA 1) with `HiddenSectors = 1` and `DriveNumber = 0x80` (`C:`). This allows MS-DOS floppy boot disks to boot directly to `C:\>` while preserving XUB's `Booting D>>C` drive-swapping behavior on PCs that already have physical floppy drives and a primary hard disk—all without modifying the `.img` files on the SD card.
* **High-Speed Buffered Writes & Safe Flush Indicator:** Uses a static RAM burst buffer, `2048`-byte UART RX ring buffer, and `500 ms` idle-deferred SD flush. Displays **`M*:` / `S*:`** on the OLED while writes are buffered in RAM and clears to **`M:` / `S:`** once committed to the SD card.
* **SD Contiguous Cluster Verification:** Automatically checks `contiguousRange()` on mount and flags fragmented disk images (`FRAG`) that may reduce write speed.
* **Dual OLED Resolution (180° Rotated) & Cyrillic UTF-8 Support:** Configured for **180-degree rotated** display mounting (`display.setRotation(2)`), runtime-switchable between **128x32** (`5x7` Cyrillic font, 4 lines) and **128x64** (`6x12` Cyrillic font, 6 lines) with marquee scrolling, 60-second auto-dimming, and automatic phonetic Cyrillic-to-ASCII transliteration for XTIDE ATA Identify strings.
* **On-Demand Two-Way Wi-Fi File Manager & OTA:** Includes an on-screen Wi-Fi scanner with rotary-encoder password entry (plus automatic `XTIDE-SD` AP fallback), **ArduinoOTA**, and a browser-based file manager supporting **two-way `.img` downloads**, **pre-allocated blank FDD/HDD image creation**, folder browsing/creation, uploads with automatic slot remounting, and active `[MASTER]`/`[SLAVE]` badges.
* **Persistent Configuration (`/XTIDE.INI`):** Saves selected baud rate, mounted Master (`U0`) and Slave (`U1`) paths, independent Read-Only (`RO`/`RW`) flags, OLED resolution, and Wi-Fi credentials.

---

## 2. System Block Diagram & Pin Assignment

![XTIDE Serial Drive Server Wiring Diagram](wiring-diagram.svg)

This design uses **Hardware HSPI** for the MicroSD card (powered from **`3V3`**), **Hardware `UART0`** for the 5 V MAX232 transceiver (with a **330 Ω series protection resistor** on `RX`), **`D3`/`D4`** for the I2C OLED display, and **`D1`/`D2`/`D0`** for the rotary encoder.

---

## 3. Complete Pin-to-Pin Connection Table
+-----------------------------------------------------------------------------+
|                        NODEMCU v2 / v3 (ESP8266)                            |
|                                                                             |
|  [3V3] ---------------------------------------------------+-----------+     |
|                                                                       |     |
|  [GND] -----+---------------+---------------+-------------+---------------+ |
|             |               |               |             |               | |
|  [D3 / GPIO0]  --- I2C SDA (10k Pull-Up) -->| OLED        |               | |
|  [D4 / GPIO2]  --- I2C SCL (10k Pull-Up) -->| (SSD1306)   |               | |
|             |                               +-------------+               | |
|             |                                             |               | |
|  [D5 / GPIO14] --- SPI SCK ------------------------------>| MicroSD       | |
|  [D6 / GPIO12] --- SPI MISO <-----------------------------| Module        | |
|  [D7 / GPIO13] --- SPI MOSI ----------------------------->| (3.3V Supply) | |
|  [D8 / GPIO15] --- SPI CS (10k Pull-Down) --------------->|               | |
|             |                                             +---------------+ |
|             |                                                             | |
|             |                                             +---------------+ |
|  [D1 / GPIO5]  --- Encoder CLK (S1) <--------------------| Rotary         | |
|  [D2 / GPIO4]  --- Encoder DT  (S2) <--------------------| Encoder        | |
|  [D0 / GPIO16] --- Encoder SW  (10k Ext Pull-Up) <-------| (KY-040)       | |
|             |                                             +---------------+ |
|             |                                                             | |
|  [TX / GPIO1]  --- UART0 TX ---> [Jumper/Switch] ------->| MAX232 (5V)    | |
|  [RX / GPIO3]  --- UART0 RX <--- [Jumper/Switch] <-[330Ω]| VCC=VU (5V)    | |
+------------------------------------------------------------+----------------+
                                                                  |
                                                         [RS-232 +/-9V]
                                                                  |
                                                                  v
                                                   +-----------------------------+
                                                   |   DE-9 Female (Null-Modem)  |
                                                   |   Pin 2 (RX) <- MAX232 T1   |
                                                   |   Pin 3 (TX) -> MAX232 R1   |
                                                   |   Pin 5 (GND)               |
                                                   |   Loopbacks: 4-6-1 & 7-8    |
                                                   +-----------------------------+


| NodeMCU Pin | ESP8266 GPIO | Target Component | Target Pin | Electrical / Boot Note |
| :--- | :--- | :--- | :--- | :--- |
| **VU** | 5 V USB Rail | MAX232 Transceiver | VCC | Powers 5 V MAX232 charge pump |
| **3V3** (all pins) | 3.3 V Rail | OLED, SD, Encoder | VCC / 3V3 / + | Powers 3.3 V logic, MicroSD card & pull-ups |
| **GND** (all pins) | Ground | OLED, SD, MAX232, Encoder, DE-9 | GND / Pin 5 | Common ground across all modules |
| **D3** | GPIO0 | I2C OLED (SSD1306) | SDA | Must stay **HIGH** at boot (OLED I2C pull-up keeps HIGH) |
| **D4** | GPIO2 | I2C OLED (SSD1306) | SCL / SCK | Must stay **HIGH** at boot (OLED I2C pull-up keeps HIGH) |
| **D5** | GPIO14 | MicroSD Card Module | SCK / CLK | Hardware HSPI Clock |
| **D6** | GPIO12 | MicroSD Card Module | MISO / DO | Hardware HSPI MISO |
| **D7** | GPIO13 | MicroSD Card Module | MOSI / DI | Hardware HSPI MOSI |
| **D8** | GPIO15 | MicroSD Card Module | CS | Must stay **LOW** at boot (include 10 kOhm to GND) |
| **D1** | GPIO5 | Rotary Encoder | CLK / S1 | Safe boot pin (internal/module pull-up) |
| **D2** | GPIO4 | Rotary Encoder | DT / S2 | Safe boot pin (internal/module pull-up) |
| **D0** | GPIO16 | Rotary Encoder | SW / Key (Active LOW) | No internal pull-up; requires external 10 kOhm to 3.3 V |
| **TX** | GPIO1 | MAX232 Transceiver | T1IN (TX) | Direct 3.3 V -> 5 V TTL input; isolate via switch when flashing |
| **RX** | GPIO3 | MAX232 Transceiver | R1OUT (RX) via **330 Ω** | **330 Ω resistor in series** limits 5 V -> 3.3 V clamp current |

---

## 4. RS-232 & Null-Modem Connector Wiring (DE-9 Female)

Vintage PC COM ports are **DTE** (Data Terminal Equipment) with a **DE-9 Male** (or DB-25 Male) connector. Wire your device with a **DE-9 Female** connector so it plugs directly into the PC's COM port (or use a straight-through serial cable) with the null-modem crossovers built right into your board:

* **MAX232 T1OUT** -> **DE-9 Pin 2** (PC Receive Data / RD)
* **MAX232 R1IN** <- **DE-9 Pin 3** (PC Transmit Data / TD)
* **GND** <-> **DE-9 Pin 5** (Signal Ground)
* **PC-Side Handshake Loopbacks (Solder directly on the back of the DE-9 Female connector):**
  * Bridge **Pin 7 (RTS)** <-> **Pin 8 (CTS)**
  * Bridge **Pin 4 (DTR)** <-> **Pin 6 (DSR)** <-> **Pin 1 (DCD)**

*Why loop back the handshake pins?* BIOS `INT 14h` and direct 8250/16550 UART routines in XTIDE check `CTS` and `DSR` before shifting bytes out. Tying `RTS-CTS` and `DTR-DSR-DCD` locally on the DE-9 plug prevents the vintage PC from hanging if a wire breaks or when powering the NodeMCU on/off.

---

## 5. Critical Hardware Caveats & Modifications

1. **5 V MAX232 Power (`VU`) & 330 Ω Series Protection Resistor on `RX`:**
   * Power the MAX232 module's `VCC` from NodeMCU **`VU` (5 V USB output)** so its internal charge pump generates full +/-9 V RS-232 swing levels for vintage PC COM ports.
   * Place a **330 Ω resistor in series** between **MAX232 `R1OUT` (5 V TTL output)** and **NodeMCU `RX` (`GPIO3`, 3.3 V logic)**. The series resistor safely limits current into the ESP8266's internal ESD protection diode without rounding fast edges at 115,200 bps.
   * NodeMCU `TX` (`GPIO1`, 3.3 V) connects directly to MAX232 `T1IN` without level shifting since MAX232 TTL inputs recognize > 2.0 V as HIGH.
2. **MicroSD Module 3.3 V Power (`3V3`):**
   * The MicroSD card module is powered directly from the NodeMCU's **`3V3`** rail.
   * **Note for 5 V-style Arduino MicroSD modules:** If using a module that has an onboard `AMS1117-3.3` LDO regulator, bridge its `VIN` and `VOUT` pins so the SD card receives the full `3.3 V` without a voltage drop (native 3.3 V MicroSD breakout boards without an LDO work directly on `3V3` with no modification).
3. **USB Flashing Isolation Switch (`TX`/`RX`):**
   * Because NodeMCU's onboard CH340/CP2102 USB-to-Serial chip shares `GPIO1` (`TX`) and `GPIO3` (`RX`), contention with MAX232 `R1OUT` will block serial firmware uploads.
   * Use a **DPDT slide switch** or **2x2 jumper header** on `TX` and `RX` to isolate the MAX232 during USB flashing, or update wirelessly via **ArduinoOTA** (`xtide-sd.local`) once the initial firmware is loaded.
4. **Boot-Strapping Pull-Ups/Pull-Downs:**
   * Most I2C OLED breakouts include onboard `4.7 kOhm`–`10 kOhm` pull-up resistors on `SDA` and `SCL`, which keep `D3` (`GPIO0`) and `D4` (`GPIO2`) safely **HIGH** during boot. If using a bare OLED without pull-ups, add external `10 kOhm` pull-ups to `3V3`.
   * **`D0` (`GPIO16`)** has no internal pull-up resistor on the ESP8266; add an external **`10 kOhm` pull-up resistor from `D0` to `3V3`** so encoder button clicks register reliably.
   * Add a **`10 kOhm` pull-down resistor from `D8` (`GPIO15`) to `GND`** if your SD module does not pull `CS` low; if `GPIO15` floats high at power-on, the ESP8266 will fail to boot from flash.

---

## 6. Test & Benchmark Suite (`xtide_sertest`)

A Linux C test harness (`xtide_sertest.c`) is included to verify protocol compliance, non-destructive sector R/W, FAT12/FAT16 filesystem operations, and sustained throughput over a PC serial port or USB-to-RS232 adapter.

### Build
```bash
gcc -O2 -Wall xtide_sertest.c -o xtide_sertest

## 7. Build a bootable DOS hdd image

dd if=/dev/zero of=dos32mb.img bs=512 count=64512
qemu-system-i386 -fda /path-to-bootable-floppy -hda dos32mb.img -boot a

