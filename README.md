# XTIDE Serial Drive Server (NodeMCU ESP8266)

A standalone, Gotek-style **XTIDE Universal BIOS (XUB) Serial Drive Server** built on a NodeMCU (ESP8266), MAX3232/MAX232 RS-232 transceiver, MicroSD card module, I2C OLED display, and rotary encoder. It emulates a host PC running `SerDrive.exe`, allowing vintage PCs to mount and boot from flat disk/floppy images (`.img` / `.ima`) over a serial COM port.

---

## 1. System Block Diagram & Pin Assignment

This design uses **Hardware SPI** for the MicroSD card and **Hardware `UART0`** for the MAX3232/MAX232 transceiver to ensure zero dropped bytes at 115,200 bps and reliable SD sector streaming.

```text
+-----------------------------------------------------------------------------+
|                        NODEMCU v2 / v3 (ESP8266)                            |
|                                                                             |
|  [3V3] -----------------------------------+---------------+---------------+ |
|  [GND] -----------------------------------+---------------+---------------+ |
|                                           |               |               | |
|  [D1 / GPIO5]  --- I2C SCL -------------->| OLED Display  |               | |
|  [D2 / GPIO4]  --- I2C SDA -------------->| (SSD1306)     |               | |
|                                           +---------------+               | |
|                                                           |               | |
|  [D5 / GPIO14] --- SPI SCK ------------------------------>| MicroSD       | |
|  [D6 / GPIO12] --- SPI MISO ----------------------------->| Module        | |
|  [D7 / GPIO13] --- SPI MOSI ----------------------------->| (3.3V Bypass) | |
|  [D8 / GPIO15] --- SPI CS (10k Pull-Down) --------------->|               | |
|                                                           +---------------+ |
|                                                                           | |
|  [D0 / GPIO16] --- Encoder CLK (10k Ext Pull-Up) -------->| Rotary        | |
|  [D3 / GPIO0]  --- Encoder DT  (10k Pull-Up) ------------>| Encoder       | |
|  [D4 / GPIO2]  --- Encoder SW  (10k Pull-Up) ------------>| (KY-040)      | |
|                                                           +---------------+ |
|                                                                           | |
|  [TX / GPIO1]  --- UART0 TX ---> [Jumper/Switch] ---> MAX3232 T1IN          |
|  [RX / GPIO3]  --- UART0 RX <--- [Jumper/Switch] <--- MAX3232 R1OUT         |
+-----------------------------------------------------------------------------+
                                                               |
                                                      [RS-232 +/-10V]
                                                               |
                                                               v
                                                +-----------------------------+
                                                |   DE-9 Female (Null-Modem)  |
                                                |   Pin 2 (RX) <- MAX3232 T1  |
                                                |   Pin 3 (TX) -> MAX3232 R1  |
                                                |   Pin 5 (GND)               |
                                                |   Loopbacks: 4-6-1 & 7-8    |
                                                +-----------------------------+
```

---

## 2. Complete Pin-to-Pin Connection Table

| NodeMCU Pin | ESP8266 GPIO | Target Component | Target Pin | Electrical / Boot Note |
| :--- | :--- | :--- | :--- | :--- |
| **3V3** (all pins) | 3.3 V Rail | OLED, SD, MAX3232, Encoder | VCC / 3V3 / + | Powers all 3.3 V logic |
| **GND** (all pins) | Ground | OLED, SD, MAX3232, Encoder, DE-9 | GND / Pin 5 | Common ground across all modules |
| **D1** | GPIO5 | I2C OLED (SSD1306/SH1106) | SCL / SCK | Safe boot pin |
| **D2** | GPIO4 | I2C OLED (SSD1306/SH1106) | SDA | Safe boot pin |
| **D5** | GPIO14 | MicroSD Card Module | SCK / CLK | Hardware HSPI Clock |
| **D6** | GPIO12 | MicroSD Card Module | MISO / DO | Hardware HSPI MISO |
| **D7** | GPIO13 | MicroSD Card Module | MOSI / DI | Hardware HSPI MOSI |
| **D8** | GPIO15 | MicroSD Card Module | CS | Must stay **LOW** at boot (include 10 kOhm to GND) |
| **D0** | GPIO16 | Rotary Encoder | CLK (A) | No internal pull-up; needs external 10 kOhm to 3.3 V |
| **D3** | GPIO0 | Rotary Encoder | DT (B) | Must stay **HIGH** at boot (10 kOhm pull-up on KY-040) |
| **D4** | GPIO2 | Rotary Encoder | SW (Button) | Must stay **HIGH** at boot (add external 10 kOhm pull-up) |
| **TX** | GPIO1 | MAX3232 Transceiver | T1IN | Isolate via jumper/switch when flashing over USB |
| **RX** | GPIO3 | MAX3232 Transceiver | R1OUT | Isolate via jumper/switch when flashing over USB |

---

## 3. RS-232 & Null-Modem Connector Wiring (DE-9 Female)

Vintage PC COM ports are **DTE** (Data Terminal Equipment) with a **DE-9 Male** (or DB-25 Male) connector. Wire your device with a **DE-9 Female** connector so it plugs directly into the PC's COM port (or use a straight-through serial cable) with the null-modem crossovers built right into your board:

* **MAX3232 T1OUT** -> **DE-9 Pin 2** (PC Receive Data / RD)
* **MAX3232 R1IN** <- **DE-9 Pin 3** (PC Transmit Data / TD)
* **GND** <-> **DE-9 Pin 5** (Signal Ground)
* **PC-Side Handshake Loopbacks (Solder directly on the back of the DE-9 Female connector):**
  * Bridge **Pin 7 (RTS)** <-> **Pin 8 (CTS)**
  * Bridge **Pin 4 (DTR)** <-> **Pin 6 (DSR)** <-> **Pin 1 (DCD)**

*Why loop back the handshake pins?* BIOS `INT 14h` and direct 8250/16550 UART routines in XTIDE check `CTS` and `DSR` before shifting bytes out. Tying `RTS-CTS` and `DTR-DSR-DCD` locally on the DE-9 plug prevents the vintage PC from hanging if a wire breaks or when powering the NodeMCU on/off.

---

## 4. Critical Hardware Caveats & Modifications

1. **Using a 5 V MAX232 vs. 3.3 V MAX3232:**
   * If you have a **MAX3232** board, power it directly from NodeMCU **`3V3`**.
   * If you only have a **5 V MAX232** (like the classic DIP-16 MAX232N), power its `VCC` from NodeMCU **`VIN` / `VU` (5 V)** and place a simple **voltage divider** (`1 kOhm` series + `2 kOhm` to GND) between **MAX232 `R1OUT` (5 V)** and **NodeMCU `RX` (GPIO3, 3.3 V max)**. NodeMCU `TX` (3.3 V) drives MAX232 `T1IN` directly without level shifting since MAX232 TTL inputs recognize > 2.0 V as HIGH.
2. **MicroSD Module 3.3 V Regulator Bypass:**
   * Standard Arduino MicroSD modules have an onboard `AMS1117-3.3` regulator and `74LVC125A` buffer designed for 5 V `VCC`. If fed `3.3 V` into `VCC`, the `AMS1117` drops it to ~2.2 V and the SD card fails to initialize.
   * **Fix:** Either power the SD module's `VCC` from NodeMCU **`VIN` (5 V)** (the onboard `74LVC125A` buffer keeps MISO/MOSI/SCK at 3.3 V safe levels), **or** bridge the input and output pins of the SD module's `AMS1117` regulator if running strictly off `3V3`.
3. **USB Flashing Isolation Switch (`TX`/`RX`):**
   * Because NodeMCU's onboard CH340/CP2102 USB-to-Serial chip shares `GPIO1` (`TX`) and `GPIO3` (`RX`), fighting the MAX3232 `R1OUT` line will block firmware uploads.
   * Put a **DPDT slide switch** or **2x2 jumper header** on `TX` and `RX` so you can disconnect the MAX3232 during USB flashing, or flash wirelessly via **ArduinoOTA** once the initial firmware is loaded.
4. **Boot-Strapping Pull-Ups/Pull-Downs:**
   * Most KY-040 rotary encoder boards include 10 kOhm pull-up resistors on `CLK` and `DT`, but **omit** the pull-up on `SW` (pushbutton). Add an external **10 kOhm resistor from `D4` (GPIO2) to `3V3`**, and verify `D0` (GPIO16) has a 10 kOhm pull-up to `3V3` so encoder clicks register cleanly.
   * Add a **10 kOhm pull-down resistor from `D8` (GPIO15) to `GND`** if your SD module doesn't already pull `CS` low; if `GPIO15` floats high at power-on, the ESP8266 will fail to boot from flash.


make
./xtide_sertest -p /dev/ttyUSB0 -b 9600
./xtide_sertest -p /dev/ttyS0 -b 115200 --write-test
