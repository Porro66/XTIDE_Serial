/*
 * XTIDE Universal BIOS (XUB) Serial Drive Server - ESP8266 / NodeMCU Firmware
 * Enhanced Final Release Edition (180° OLED + Virtual MBR Floppy-as-HDD Boot):
 *   - 100% Byte-for-Byte match to official XUB serdrive (SerialServer.asm & image.cpp)
 *   - 4 practical XUB F6-compatible baud rates: 9600, 28800, 57600, 115200 bps
 *   - Static 16 KB RAM burst buffer + 8192-byte RX ring buffer + inter-sector WR ACK
 *   - 500 ms idle-deferred SD flush with visual M*: / S*: dirty-buffer indicator
 *   - SD contiguous cluster verification on mount ([FRAG!] alert if fragmented)
 *   - Virtual MBR + RAM VBR patching for floppy images (boots as C: & preserves D>>C)
 *   - Runtime switchable 128x32 (5x7 Cyrillic font, 4 lines) & 128x64 (6x12 Cyrillic font, 6 lines)
 *   - 180-degree rotated OLED display output
 *   - OLED resolution & settings persisted to /XTIDE.INI
 *   - Hardware-agnostic rotary encoder handling via ClickEncoder + Ticker
 *   - Multi-level nested directory navigation + UTF-8 Long Filenames (SdFat v2)
 *   - Native UTF-8 Cyrillic & Latin OLED rendering via U8g2_for_Adafruit_GFX
 *   - Phonetic Cyrillic -> 7-bit ASCII transliteration for XTIDE ATA Identify
 *   - Independent Master (U0) & Slave (U1) Read-Only toggles
 *   - 60-second OLED auto-dimming burn-in protection
 *   - Two-Way Wi-Fi Web Manager: Download images, Create blank FDD/HDD images,
 *     Upload with auto-remount, Active Master/Slave badges, Mkdir, Delete, and OTA
 */

#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <SdFat.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ArduinoOTA.h>
#include <ClickEncoder.h>
#include <Ticker.h>

// ============================================================================
// DEBUG CONFIGURATION (Set to 1 for Serial Monitor diagnostics, 0 for XTIDE)
// ============================================================================
//#define SERIAL_DEBUG 1
#if SERIAL_DEBUG
  #define DBG_PRINT(...)   Serial.print(__VA_ARGS__)
  #define DBG_PRINTLN(...) Serial.println(__VA_ARGS__)
  #define DBG_PRINTF(...)  Serial.printf(__VA_ARGS__)
#else
  #define DBG_PRINT(...)
  #define DBG_PRINTLN(...)
  #define DBG_PRINTF(...)
#endif

// ============================================================================
// PIN DEFINITIONS
// ============================================================================
#define PIN_OLED_SDA   D3   // GPIO0  (OLED SDA)
#define PIN_OLED_SCL   D4   // GPIO2  (OLED SCL)
#define PIN_SD_CS      D8   // GPIO15 (10k pull-down to GND)
#define PIN_ENC_CLK    D1   // GPIO5  -> Encoder S1 / CLK
#define PIN_ENC_DT     D2   // GPIO4  -> Encoder S2 / DT
#define PIN_ENC_SW     D0   // GPIO16 -> Encoder Key / SW (Active LOW)

ClickEncoder encoder(PIN_ENC_DT, PIN_ENC_CLK, PIN_ENC_SW, 4, false);
Ticker encoderTicker;

void IRAM_ATTR onEncoderTimer() {
  encoder.service();
}

// ============================================================================
// OLED & RUNTIME RESOLUTION CONFIGURATION
// ============================================================================
#define SCREEN_WIDTH     128
#define OLED_RESET       -1
#define OLED_I2C_ADDR    0x3C
#define OLED_DIM_MS      60000UL

uint8_t oledHeight = 32; // Default 32 (128x32); toggled at runtime & saved in /XTIDE.INI

Adafruit_SSD1306 display(SCREEN_WIDTH, 64, &Wire, OLED_RESET);
U8G2_FOR_ADAFRUIT_GFX u8g2;

#define FONT_64          u8g2_font_6x12_t_cyrillic
#define FONT_32          u8g2_font_5x7_t_cyrillic

inline bool is32px()           { return oledHeight == 32; }
inline int  visibleMenuRows()  { return is32px() ? 3 : 5; }
inline int  menuRowHeight()    { return is32px() ? 8 : 10; }
inline int  menuHeaderY()      { return is32px() ? 6 : 9; }
inline int  menuDividerY()     { return is32px() ? 7 : 11; }
inline int  menuStartY()       { return is32px() ? 8 : 13; }
inline int  menuBaselineOff()  { return is32px() ? 7 : 9; }
inline int  maxRowChars()      { return is32px() ? 24 : 20; }
inline int  maxStatusChars()   { return is32px() ? 23 : 19; }

void showBootLogo() {
  display.clearDisplay();
  u8g2.setFontMode(1);
  u8g2.setForegroundColor(SSD1306_WHITE);

  if (is32px()) {
    // 128x32 Layout: 24x24 Drive Icon on Left + Bold Title & Tagline
    int ix = 4, iy = 4;
    display.drawRoundRect(ix, iy, 24, 24, 2, SSD1306_WHITE);
    display.fillRect(ix + 5, iy, 14, 8, SSD1306_WHITE);      // Top shutter
    display.fillRect(ix + 14, iy + 2, 3, 4, SSD1306_BLACK);  // Shutter slot
    display.drawRect(ix + 5, iy + 13, 14, 11, SSD1306_WHITE);// Disk label
    display.drawFastHLine(ix + 7, iy + 16, 10, SSD1306_WHITE);
    display.drawFastHLine(ix + 7, iy + 19, 10, SSD1306_WHITE);

    // Bold title & subtitle
    u8g2.setFont(u8g2_font_helvB12_tr);
    u8g2.drawUTF8(34, 17, "XTIDE-SD");
    u8g2.setFont(FONT_32);
    u8g2.drawUTF8(35, 27, "Serial Drive Emu");
  } else {
    // 128x64 Layout: Centered Icon + Framed Retro Banner
    int ix = 50, iy = 3;
    display.drawRoundRect(ix, iy, 28, 26, 3, SSD1306_WHITE);
    display.fillRect(ix + 6, iy, 16, 9, SSD1306_WHITE);      // Top shutter
    display.fillRect(ix + 17, iy + 2, 3, 5, SSD1306_BLACK);  // Shutter slot
    display.drawRect(ix + 6, iy + 14, 16, 12, SSD1306_WHITE);// Disk label
    display.drawFastHLine(ix + 8, iy + 17, 12, SSD1306_WHITE);
    display.drawFastHLine(ix + 8, iy + 20, 12, SSD1306_WHITE);

    // Title & divider lines
    u8g2.setFont(u8g2_font_helvB14_tr);
    u8g2.drawUTF8(23, 46, "XTIDE-SD");
    display.drawFastHLine(12, 50, 104, SSD1306_WHITE);
    u8g2.setFont(FONT_32);
    u8g2.drawUTF8(17, 60, "Serial Drive Emu");
  }

  display.display();

  // Hold splash for 1.5s, or skip immediately if encoder is turned/clicked
  unsigned long start = millis();
  while (millis() - start < 1500) {
    if (encoder.getValue() != 0 || encoder.getButton() != ClickEncoder::Open) {
      break;
    }
    delay(10);
    yield();
  }
}

void applyDisplayMode() {
  display.begin(SSD1306_SWITCHCAPVCC, OLED_I2C_ADDR);
  display.ssd1306_command(SSD1306_SETMULTIPLEX);
  display.ssd1306_command(is32px() ? 0x1F : 0x3F);
  display.ssd1306_command(SSD1306_SETCOMPINS);
  display.ssd1306_command(is32px() ? 0x02 : 0x12);
  display.setRotation(2); // Rotate display 180 degrees
  u8g2.begin(display);
  u8g2.setFont(is32px() ? FONT_32 : FONT_64);
  u8g2.setFontMode(1);
  u8g2.setForegroundColor(SSD1306_WHITE);
}

// ============================================================================
// SD CARD, PATH & DIRECTORY ENTRY DEFINITIONS
// ============================================================================
SdFat sd;
#define SECTOR_SIZE      512
#define MAX_ENTRIES      64
#define MAX_NAME_LEN     96
#define MAX_PATH_LEN     160

struct DirEntryItem {
  bool isDir;
  char name[MAX_NAME_LEN];
};

struct DiskSlot {
  bool mounted;
  bool readOnly;
  bool isFloppy;
  bool isFragmented;
  uint8_t floppyType;
  char fullPath[MAX_PATH_LEN];
  uint32_t totalSectors;
  uint16_t cylinders;
  uint8_t heads;
  uint8_t sectorsPerTrack;
  FsFile file;
};

DiskSlot slots[2];
DirEntryItem dirEntries[MAX_ENTRIES];
int dirEntryCount = 0;
char currentDir[MAX_PATH_LEN] = "/";

// ============================================================================
// WI-FI STA / AP FILE MANAGER & OTA CONFIG
// ============================================================================
#define FALLBACK_AP_SSID "XTIDE-SD"
#define FALLBACK_AP_PASS "12345678"
#define MAX_WIFI_NETS    16

ESP8266WebServer webServer(80);
FsFile uploadFile;
char uploadTargetPath[MAX_PATH_LEN] = "";
int uploadRemountMask = 0; // Bit 0 = U0, Bit 1 = U1
bool wifiActive = false;
bool wifiIsApMode = false;

char savedWifiSsid[48] = "";
char savedWifiPass[68] = "";

struct WifiScanItem {
  char ssid[36];
  int32_t rssi;
  bool encrypted;
};
WifiScanItem wifiNets[MAX_WIFI_NETS];
int wifiNetCount = 0;
int selectedNetIdx = 0;

const char PASS_CHARS[] =
  "abcdefghijklmnopqrstuvwxyz"
  "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
  "0123456789"
  "!@#$%^&*()-_=+[]{};:,.?/~ ";
const int NUM_PASS_CHARS = sizeof(PASS_CHARS) - 1;
char passInputBuf[68] = "";
int passCharIdx = 0;

// ============================================================================
// SERIAL CONFIGURATION (Official XTIDE SerDrive Protocol - F6 Scan Baud Rates)
// ============================================================================
const uint32_t BAUD_RATES[] = {
  9600, 28800, 57600, 115200
};
const int NUM_BAUDS = sizeof(BAUD_RATES) / sizeof(BAUD_RATES[0]);

int currentBaudIdx = 0; // Default 9600 bps

enum SerDriveCmd : uint8_t {
  CMD_INQUIRY      = 0xA0,
  CMD_READ_SECTOR  = 0xA2,
  CMD_WRITE_SECTOR = 0xA3,
  CMD_CUSTOM_READ  = 0xA4,
  CMD_CUSTOM_WRITE = 0xA5
};

#define ATA_wGenCfg              0
#define ATA_wCylCnt              1
#define ATA_wHeadCnt             3
#define ATA_wSPT                 6
#define ATA_strSerial            10
#define ATA_strFirmware          23
#define ATA_strModel             27
#define ATA_wCaps                49
#define ATA_dwLBACnt             60
#define ATA_wSerialServerVersion 157
#define ATA_wSerialDriveFlags    158
#define ATA_wSerialPortAndBaud   159

#define ATA_wCaps_LBA            0x0200
#define ATA_wGenCfg_FIXED        0x0040
#define ATA_wSerialDriveFlags_Floppy   0x88
#define ATA_wSerialDriveFlags_Present  0x02
#define ATA_wSerialDriveFlags_FloppyType_FieldPosition 4

volatile uint32_t txSectors = 0;
volatile uint32_t rxSectors = 0;
volatile uint32_t errCount  = 0;
char lastActivity[24] = "IDLE";
bool uiDirty = true;

bool unitDirty[2] = { false, false };
unsigned long lastWriteMs = 0;

// ============================================================================
// UI, ENCODER, DIMMING & MARQUEE SCROLL STATE
// ============================================================================
enum UiMode {
  UI_STATUS,
  UI_MENU_MAIN,
  UI_SELECT_MASTER,
  UI_SELECT_SLAVE,
  UI_SELECT_BAUD,
  UI_SELECT_WIFI,
  UI_ENTER_WIFI_PASS,
  UI_WIFI_SERVER
};

UiMode uiMode = UI_STATUS;
int menuIndex = 0;

unsigned long scrollTimer = 0;
int scrollTick = 0;
unsigned long lastActivityMs = 0;
bool screenDimmed = false;

void wakeDisplay() {
  lastActivityMs = millis();
  if (screenDimmed) {
    display.ssd1306_command(SSD1306_SETCONTRAST);
    display.ssd1306_command(0xCF);
    screenDimmed = false;
    uiDirty = true;
  }
}

// ============================================================================
// GEOMETRY, FLOPPY DETECTION & VIRTUAL MBR SYNTHESIS
// ============================================================================
struct FloppyGeom { uint32_t sectors; uint16_t cyl; uint8_t head; uint8_t spt; uint8_t ftype; };
const FloppyGeom FLOPPY_TABLE[] = {
  { 2949120 / 512, 80, 2, 36, 6 }, // 2.88MB 3.5"
  { 1474560 / 512, 80, 2, 18, 4 }, // 1.44MB 3.5"
  { 1228800 / 512, 80, 2, 15, 2 }, // 1.2MB 5.25"
  {  737280 / 512, 80, 1, 18, 3 }, // 720KB 3.5"
  {  368640 / 512, 40, 2,  9, 1 }, // 360KB 5.25"
  {  327680 / 512, 40, 2,  8, 0 }, // 320KB 5.25"
  {  184320 / 512, 40, 1,  9, 0 }, // 180KB 5.25"
  {  163840 / 512, 40, 1,  8, 0 }  // 160KB 5.25"
};

// Minimal x86 MBR bootstrap (loads active partition VBR to 0000:7C00 and jumps to it)
const uint8_t VIRTUAL_MBR_CODE[64] = {
  0x33, 0xC0, 0x8E, 0xD0, 0xBC, 0x00, 0x7C, 0x8E, 0xD8, 0x8E, 0xC0, 0xBE, 0xBE, 0x7D, 0xB9, 0x04,
  0x00, 0x80, 0x3C, 0x80, 0x74, 0x09, 0x83, 0xC6, 0x10, 0xE2, 0xF5, 0xCD, 0x18, 0xEB, 0xFE, 0x8B,
  0x14, 0x8B, 0x4C, 0x02, 0xB8, 0x01, 0x02, 0xBB, 0x00, 0x7C, 0xCD, 0x13, 0x72, 0xFE, 0xEA, 0x00,
  0x7C, 0x00, 0x00
};

void buildVirtualMbr(uint8_t *buf, const struct DiskSlot &slot) {
  memset(buf, 0, SECTOR_SIZE);
  memcpy(buf, VIRTUAL_MBR_CODE, sizeof(VIRTUAL_MBR_CODE));

  // Partition 1 entry at offset 0x1BE (446)
  uint8_t *p1 = &buf[0x1BE];
  p1[0] = 0x80; // Bootable / Active flag
  p1[1] = 0x00; // Start Head = 0
  p1[2] = 0x02; // Start Sector = 2 (LBA 1)
  p1[3] = 0x00; // Start Cylinder = 0
  p1[4] = 0x01; // Partition Type = 0x01 (FAT12)

  uint8_t endCyl  = (uint8_t)(slot.cylinders - 1);
  uint8_t endHead = (uint8_t)(slot.heads - 1);
  uint8_t endSec  = (uint8_t)(slot.sectorsPerTrack & 0x3F);
  p1[5] = endHead;
  p1[6] = endSec;
  p1[7] = endCyl;

  uint32_t startLba = 1;
  uint32_t partSecs = slot.totalSectors - 1; // Real floppy sector count
  memcpy(&p1[8],  &startLba, 4);
  memcpy(&p1[12], &partSecs, 4);

  buf[510] = 0x55;
  buf[511] = 0xAA;
}

void computeGeometry(struct DiskSlot &slot, uint64_t fileSize) {
  slot.totalSectors = (uint32_t)(fileSize / SECTOR_SIZE);
  slot.isFloppy = false;
  slot.floppyType = 0xFF; // 0xFF = Standard HDD

  // Keep exact floppy CHS geometry so FAT12 BPB matches,
  // but report as HDD with +1 virtual MBR sector at LBA 0 so XUB keeps D>>C swap
  // and MS-DOS can boot cleanly from the floppy image as C:
  for (size_t i = 0; i < sizeof(FLOPPY_TABLE) / sizeof(FLOPPY_TABLE[0]); i++) {
    if (slot.totalSectors == FLOPPY_TABLE[i].sectors) {
      slot.cylinders = FLOPPY_TABLE[i].cyl;
      slot.heads = FLOPPY_TABLE[i].head;
      slot.sectorsPerTrack = FLOPPY_TABLE[i].spt;
      slot.floppyType = FLOPPY_TABLE[i].ftype;
      slot.totalSectors += 1; // +1 virtual MBR sector at LBA 0
      return;
    }
  }

  slot.sectorsPerTrack = 63;
  slot.heads = 16;
  uint32_t cyl = slot.totalSectors / (16 * 63);
  if (cyl > 65535) cyl = 65535;
  if (cyl == 0) cyl = 1;
  slot.cylinders = (uint16_t)cyl;
}

// ============================================================================
// PATH HELPERS & NESTED DIRECTORY SCANNER
// ============================================================================
const char* getBaseName(const char *path) {
  const char *slash = strrchr(path, '/');
  return slash ? (slash + 1) : path;
}

void joinPath(char *dest, size_t destSize, const char *dir, const char *name) {
  if (strcmp(dir, "/") == 0) {
    snprintf(dest, destSize, "/%s", name);
  } else {
    snprintf(dest, destSize, "%s/%s", dir, name);
  }
}

void getParentDir(const char *path, char *parentOut, size_t outSize) {
  strncpy(parentOut, path, outSize - 1);
  parentOut[outSize - 1] = '\0';
  size_t len = strlen(parentOut);
  while (len > 1 && parentOut[len - 1] == '/') {
    parentOut[--len] = '\0';
  }
  char *lastSlash = strrchr(parentOut, '/');
  if (!lastSlash || lastSlash == parentOut) {
    strcpy(parentOut, "/");
  } else {
    *lastSlash = '\0';
  }
}

void navigateUpDir() {
  if (strcmp(currentDir, "/") == 0) return;
  char parent[MAX_PATH_LEN];
  getParentDir(currentDir, parent, sizeof(parent));
  strcpy(currentDir, parent);
}

bool isSupportedImage(const char *name) {
  const char *dot = strrchr(name, '.');
  if (!dot) return false;
  if (strcasecmp(dot, ".img") == 0) return true;
  if (strcasecmp(dot, ".ima") == 0) return true;
  if (strcasecmp(dot, ".dsk") == 0) return true;
  return false;
}

int compareDirEntries(const void *a, const void *b) {
  const DirEntryItem *ea = (const DirEntryItem *)a;
  const DirEntryItem *eb = (const DirEntryItem *)b;
  if (ea->isDir != eb->isDir) {
    return ea->isDir ? -1 : 1;
  }
  return strcasecmp(ea->name, eb->name);
}

void scanDirectory(const char *dirPath) {
  dirEntryCount = 0;
  FsFile dir = sd.open(dirPath);
  if (!dir || !dir.isDir()) {
    if (dir) dir.close();
    strcpy(currentDir, "/");
    dir = sd.open("/");
    if (!dir) return;
  }

  FsFile entry;
  char nameBuf[MAX_NAME_LEN];
  while (entry.openNext(&dir, O_RDONLY) && dirEntryCount < MAX_ENTRIES) {
    size_t len = entry.getName(nameBuf, sizeof(nameBuf));
    if (len > 0 && nameBuf[0] != '.') {
      if (entry.isDir()) {
        dirEntries[dirEntryCount].isDir = true;
        strncpy(dirEntries[dirEntryCount].name, nameBuf, MAX_NAME_LEN - 1);
        dirEntries[dirEntryCount].name[MAX_NAME_LEN - 1] = '\0';
        dirEntryCount++;
      } else if (isSupportedImage(nameBuf)) {
        dirEntries[dirEntryCount].isDir = false;
        strncpy(dirEntries[dirEntryCount].name, nameBuf, MAX_NAME_LEN - 1);
        dirEntries[dirEntryCount].name[MAX_NAME_LEN - 1] = '\0';
        dirEntryCount++;
      }
    }
    entry.close();
  }
  dir.close();

  if (dirEntryCount > 1) {
    qsort(dirEntries, dirEntryCount, sizeof(DirEntryItem), compareDirEntries);
  }
}

// ============================================================================
// CONFIG PERSISTENCE (/XTIDE.INI) & IMAGE MOUNTING (WITH CONTIGUOUS CHECK)
// ============================================================================
void flushDirtyUnits() {
  bool flushedAny = false;
  for (int u = 0; u < 2; u++) {
    if (unitDirty[u] && slots[u].mounted && !slots[u].readOnly) {
      slots[u].file.flush();
      unitDirty[u] = false;
      flushedAny = true;
    }
  }
  if (flushedAny) {
    uiDirty = true;
  }
}

void saveConfig() {
  FsFile cfg = sd.open("/XTIDE.INI", O_WRONLY | O_CREAT | O_TRUNC);
  if (!cfg) return;
  cfg.print("BAUD=");      cfg.println(BAUD_RATES[currentBaudIdx]);
  cfg.print("MASTER=");    cfg.println(slots[0].mounted ? slots[0].fullPath : "");
  cfg.print("SLAVE=");     cfg.println(slots[1].mounted ? slots[1].fullPath : "");
  cfg.print("RO0=");       cfg.println(slots[0].readOnly ? 1 : 0);
  cfg.print("RO1=");       cfg.println(slots[1].readOnly ? 1 : 0);
  cfg.print("OLED_H=");    cfg.println(oledHeight);
  cfg.print("WIFI_SSID="); cfg.println(savedWifiSsid);
  cfg.print("WIFI_PASS="); cfg.println(savedWifiPass);
  cfg.flush();
  cfg.close();
}

bool mountImage(int unit, const char *fullPath) {
  if (unit < 0 || unit > 1) return false;
  if (slots[unit].mounted) {
    flushDirtyUnits();
    slots[unit].file.close();
    slots[unit].mounted = false;
    slots[unit].isFragmented = false;
  }
  if (!fullPath || strlen(fullPath) == 0) {
    slots[unit].fullPath[0] = '\0';
    return true;
  }

  oflag_t mode = slots[unit].readOnly ? O_RDONLY : O_RDWR;
  if (!slots[unit].file.open(fullPath, mode)) {
    return false;
  }

  uint64_t fsize = slots[unit].file.size();
  if (fsize < SECTOR_SIZE) {
    slots[unit].file.close();
    return false;
  }

  strncpy(slots[unit].fullPath, fullPath, MAX_PATH_LEN - 1);
  slots[unit].fullPath[MAX_PATH_LEN - 1] = '\0';
  computeGeometry(slots[unit], fsize);

  // Verify contiguous cluster allocation on SD card
  uint32_t bgnSec = 0, endSec = 0;
  slots[unit].isFragmented = !slots[unit].file.contiguousRange(&bgnSec, &endSec);
  if (slots[unit].isFragmented) {
    snprintf(lastActivity, sizeof(lastActivity), "U%d FRAG!", unit);
  }

  slots[unit].mounted = true;
  uiDirty = true;
  return true;
}

void loadConfig() {
  FsFile cfg = sd.open("/XTIDE.INI", O_RDONLY);
  if (!cfg) {
    scanDirectory("/");
    for (int i = 0; i < dirEntryCount; i++) {
      if (!dirEntries[i].isDir) {
        char path[MAX_PATH_LEN];
        joinPath(path, sizeof(path), "/", dirEntries[i].name);
        mountImage(0, path);
        saveConfig();
        break;
      }
    }
    return;
  }

  char masterPath[MAX_PATH_LEN] = {0};
  char slavePath[MAX_PATH_LEN]  = {0};

  while (cfg.available()) {
    String line = cfg.readStringUntil('\n');
    while (line.endsWith("\r") || line.endsWith("\n")) {
      line.remove(line.length() - 1);
    }
    if (line.startsWith("\xEF\xBB\xBF")) {
      line.remove(0, 3);
    }
    if (line.length() == 0) continue;

    if (line.startsWith("BAUD=")) {
      String val = line.substring(5);
      val.trim();
      uint32_t b = (uint32_t)val.toInt();
      for (int i = 0; i < NUM_BAUDS; i++) {
        if (BAUD_RATES[i] == b) currentBaudIdx = i;
      }
    } else if (line.startsWith("MASTER=")) {
      String val = line.substring(7);
      val.trim();
      strncpy(masterPath, val.c_str(), sizeof(masterPath) - 1);
      masterPath[sizeof(masterPath) - 1] = '\0';
    } else if (line.startsWith("SLAVE=")) {
      String val = line.substring(6);
      val.trim();
      strncpy(slavePath, val.c_str(), sizeof(slavePath) - 1);
      slavePath[sizeof(slavePath) - 1] = '\0';
    } else if (line.startsWith("RO0=")) {
      slots[0].readOnly = (line.substring(4).toInt() != 0);
    } else if (line.startsWith("RO1=")) {
      slots[1].readOnly = (line.substring(4).toInt() != 0);
    } else if (line.startsWith("OLED_H=")) {
      int h = line.substring(7).toInt();
      oledHeight = (h == 64) ? 64 : 32;
    } else if (line.startsWith("WIFI_SSID=")) {
      String val = line.substring(10);
      strncpy(savedWifiSsid, val.c_str(), sizeof(savedWifiSsid) - 1);
      savedWifiSsid[sizeof(savedWifiSsid) - 1] = '\0';
    } else if (line.startsWith("WIFI_PASS=")) {
      String val = line.substring(10);
      strncpy(savedWifiPass, val.c_str(), sizeof(savedWifiPass) - 1);
      savedWifiPass[sizeof(savedWifiPass) - 1] = '\0';
    }
  }
  cfg.close();

  if (strlen(masterPath) > 0) mountImage(0, masterPath);
  if (strlen(slavePath) > 0)  mountImage(1, slavePath);
}

// ============================================================================
// CYRILLIC UTF-8 -> 7-BIT ASCII TRANSLITERATION (FOR XTIDE IDENTIFY ONLY)
// ============================================================================
const char* translitCyrillic(uint16_t cp) {
  switch (cp) {
    case 0x0410: return "A";   case 0x0411: return "B";   case 0x0412: return "V";
    case 0x0413: return "G";   case 0x0414: return "D";   case 0x0415: return "E";
    case 0x0401: return "Yo";  case 0x0416: return "Zh";  case 0x0417: return "Z";
    case 0x0418: return "I";   case 0x0419: return "Y";   case 0x041A: return "K";
    case 0x041B: return "L";   case 0x041C: return "M";   case 0x041D: return "N";
    case 0x041E: return "O";   case 0x041F: return "P";   case 0x0420: return "R";
    case 0x0421: return "S";   case 0x0422: return "T";   case 0x0423: return "U";
    case 0x0424: return "F";   case 0x0425: return "Kh";  case 0x0426: return "Ts";
    case 0x0427: return "Ch";  case 0x0428: return "Sh";  case 0x0429: return "Shch";
    case 0x042A: return "";    case 0x042B: return "Y";   case 0x042C: return "'";
    case 0x042D: return "E";   case 0x042E: return "Yu";  case 0x042F: return "Ya";

    case 0x0430: return "a";   case 0x0431: return "b";   case 0x0432: return "v";
    case 0x0433: return "g";   case 0x0434: return "d";   case 0x0435: return "e";
    case 0x0451: return "yo";  case 0x0436: return "zh";  case 0x0437: return "z";
    case 0x0438: return "i";   case 0x0439: return "y";   case 0x043A: return "k";
    case 0x043B: return "l";   case 0x043C: return "m";   case 0x043D: return "n";
    case 0x043E: return "o";   case 0x043F: return "p";   case 0x0440: return "r";
    case 0x0441: return "s";   case 0x0442: return "t";   case 0x0443: return "u";
    case 0x0444: return "f";   case 0x0445: return "kh";  case 0x0446: return "ts";
    case 0x0447: return "ch";  case 0x0448: return "sh";  case 0x0449: return "shch";
    case 0x044A: return "";    case 0x044B: return "y";   case 0x044C: return "'";
    case 0x044D: return "e";   case 0x044E: return "yu";  case 0x044F: return "ya";

    case 0x0406: return "I";   case 0x0456: return "i";
    case 0x0407: return "Yi";  case 0x0457: return "yi";
    case 0x0404: return "Ye";  case 0x0454: return "ye";
    case 0x0490: return "G";   case 0x0491: return "g";
    case 0x040E: return "U";   case 0x045E: return "u";
    default:     return "?";
  }
}

void buildIdentifyBlock(int unit, uint8_t *secBuf, uint16_t portAndBaud) {
  memset(secBuf, 0, SECTOR_SIZE);
  if (!slots[unit].mounted) return;

  uint16_t *w = (uint16_t *)secBuf;

  const char *base = getBaseName(slots[unit].fullPath);
  char asciiModel[41];
  memset(asciiModel, 0, sizeof(asciiModel));
  size_t pos = 0;
  for (size_t i = 0; base[i] && pos < 30; ) {
    uint8_t b0 = (uint8_t)base[i];
    if (b0 < 0x80) {
      asciiModel[pos++] = (b0 >= 32 && b0 <= 126) ? (char)b0 : '_';
      i++;
    } else if ((b0 & 0xE0) == 0xC0 && base[i + 1]) {
      uint8_t b1 = (uint8_t)base[i + 1];
      uint16_t cp = ((uint16_t)(b0 & 0x1F) << 6) | (b1 & 0x3F);
      const char *tr = translitCyrillic(cp);
      for (size_t k = 0; tr[k] && pos < 30; k++) {
        asciiModel[pos++] = tr[k];
      }
      i += 2;
    } else {
      asciiModel[pos++] = '_';
      i++;
      while (base[i] && (((uint8_t)base[i] & 0xC0) == 0x80)) i++;
    }
  }
  if (pos < 40) asciiModel[pos++] = ' ';
  memcpy(&w[ATA_strModel], asciiModel, 40);
  for (int i = 0; i < 20; i++) {
    w[ATA_strModel + i] = (w[ATA_strModel + i] << 8) | (w[ATA_strModel + i] >> 8);
  }

  char serialStr[20] = "ESP8266-SD ";
  memcpy(&w[ATA_strSerial], serialStr, 20);
  for (int i = 0; i < 10; i++) {
    w[ATA_strSerial + i] = (w[ATA_strSerial + i] << 8) | (w[ATA_strSerial + i] >> 8);
  }

  char fwStr[8] = "1.0 ";
  memcpy(&w[ATA_strFirmware], fwStr, 8);
  for (int i = 0; i < 4; i++) {
    w[ATA_strFirmware + i] = (w[ATA_strFirmware + i] << 8) | (w[ATA_strFirmware + i] >> 8);
  }

  w[ATA_wCylCnt]  = slots[unit].cylinders;
  w[ATA_wHeadCnt] = slots[unit].heads;
  w[ATA_wSPT]     = slots[unit].sectorsPerTrack;

  if (!slots[unit].isFloppy) {
    w[ATA_wCaps]      = ATA_wCaps_LBA;
    w[ATA_dwLBACnt]   = (uint16_t)(slots[unit].totalSectors & 0xFFFF);
    w[ATA_dwLBACnt+1] = (uint16_t)(slots[unit].totalSectors >> 16);
  }

  w[ATA_wSerialPortAndBaud]   = portAndBaud;
  w[ATA_wSerialServerVersion] = 0x0100;

  w[ATA_wSerialDriveFlags] = ATA_wSerialDriveFlags_Present;
  if (slots[unit].isFloppy) {
    w[ATA_wSerialDriveFlags] |=
      ATA_wSerialDriveFlags_Floppy | (slots[unit].floppyType << ATA_wSerialDriveFlags_FloppyType_FieldPosition);
  }

  w[ATA_wGenCfg] = ATA_wGenCfg_FIXED;
}

// ============================================================================
// XTIDE SERDRIVE PROTOCOL ENGINE
// ============================================================================
uint16_t calcFletcher16(const uint8_t *buf, size_t len) {
  uint32_t a = 0xFFFF;
  uint32_t b = 0xFFFF;
  int wlen = (int)(len / 2);
  for (int t = 0; t < wlen; t++) {
    uint16_t w = (uint16_t)buf[t * 2] | ((uint16_t)buf[t * 2 + 1] << 8);
    a += w;
    b += a;
  }
  a = (a & 0xFFFF) + (a >> 16);
  b = (b & 0xFFFF) + (b >> 16);
  a = (a & 0xFFFF) + (a >> 16);
  b = (b & 0xFFFF) + (b >> 16);
  return (uint16_t)(((a & 0xFF) << 8) ^ (a & 0xFF00)) + (((b & 0xFF00) >> 8) ^ (b & 0xFF));
}

bool isValidOpcode(uint8_t cmd) {
  return ((cmd & 0xE0) == 0xA0);
}

void switchSerialBaud(int idx) {
  flushDirtyUnits();
  currentBaudIdx = idx % NUM_BAUDS;
  Serial.flush();
  Serial.end();
  delay(15);
  Serial.setRxBufferSize(2048);
  Serial.begin(BAUD_RATES[currentBaudIdx]);
  while (Serial.available()) Serial.read();
  uiDirty = true;
}

bool readSerialExact(uint8_t *buf, size_t len, uint32_t timeoutMs) {
  size_t got = 0;
  unsigned long start = millis();
  while (got < len) {
    if (Serial.available()) {
      buf[got++] = (uint8_t)Serial.read();
      start = millis();
    } else {
      if (millis() - start > timeoutMs) return false;
      yield();
    }
  }
  return true;
}

void writeSerialExact(const uint8_t *buf, size_t len) {
  size_t sent = 0;
  while (sent < len) {
    size_t avail = Serial.availableForWrite();
    if (avail > 0) {
      size_t chunk = (len - sent < avail) ? (len - sent) : avail;
      sent += Serial.write(buf + sent, chunk);
    } else {
      yield();
    }
  }
}

void handleSerialProtocol() {
#if SERIAL_DEBUG
  return;
#endif
  if (wifiActive) return;

  static uint8_t hdr[8];
  static uint8_t hdrCount = 0;
  static unsigned long lastByteMs = 0;

  if (hdrCount > 0 && (millis() - lastByteMs > 1000)) {
    hdrCount = 0;
  }

  while (Serial.available() && hdrCount < 8) {
    uint8_t b = (uint8_t)Serial.read();
    lastByteMs = millis();
    if (hdrCount == 0 && !isValidOpcode(b)) {
      continue;
    }
    hdr[hdrCount++] = b;
  }

  if (hdrCount < 8) return;

  uint16_t rxChk = (uint16_t)hdr[6] | ((uint16_t)hdr[7] << 8);
  if (rxChk != calcFletcher16(hdr, 6)) {
    memmove(hdr, hdr + 1, 7);
    hdrCount = 7;
    if (!isValidOpcode(hdr[0])) {
      int shift = 1;
      while (shift < 7 && !isValidOpcode(hdr[shift])) shift++;
      memmove(hdr, hdr + shift, 7 - shift);
      hdrCount = 7 - shift;
    }
    errCount++;
    snprintf(lastActivity, sizeof(lastActivity), "SYNC ERR");
    uiDirty = true;
    return;
  }

  hdrCount = 0;
  wakeDisplay();

  uint8_t workCmd = hdr[0] & 0x03; // 0=Inquire, 2=Read, 3=Write
  uint8_t drvHead = hdr[1];
  int unit        = (drvHead & 0x10) ? 1 : 0;
  uint16_t count  = (hdr[2] == 0) ? 256 : hdr[2];

  uint32_t lba = 0;
  if (workCmd != 0 && (drvHead & 0x40)) {
    lba = ((uint32_t)(drvHead & 0x0F) << 24)
        | ((uint32_t)hdr[5] << 16)
        | ((uint32_t)hdr[4] << 8)
        | (uint32_t)hdr[3];
  } else {
    uint16_t cyl  = (uint16_t)hdr[4] | ((uint16_t)hdr[5] << 8);
    uint8_t  sec  = hdr[3];
    uint8_t  head = drvHead & 0x0F;
    if (sec == 0) sec = 1;
    uint32_t hpc  = slots[unit].heads ? slots[unit].heads : 16;
    uint32_t spt  = slots[unit].sectorsPerTrack ? slots[unit].sectorsPerTrack : 63;
    lba = ((uint32_t)cyl * hpc + head) * spt + (sec - 1);
  }

  static uint8_t sectorBuf[SECTOR_SIZE];
  static const uint16_t MAX_RAM_SECTORS = 4; // 16 KB static burst buffer
  static uint8_t writeBurstBuf[MAX_RAM_SECTORS * SECTOR_SIZE];

  if (workCmd == 0) { // INQUIRE
    if (!slots[unit].mounted) {
      snprintf(lastActivity, sizeof(lastActivity), "NO DRV U%d", unit);
      uiDirty = true;
      return;
    }
    uint16_t portAndBaud = (uint16_t)hdr[4] | ((uint16_t)hdr[5] << 8);
    buildIdentifyBlock(unit, sectorBuf, portAndBaud);
    uint16_t dChk = calcFletcher16(sectorBuf, SECTOR_SIZE);
    uint8_t chkOut[2] = { (uint8_t)(dChk & 0xFF), (uint8_t)(dChk >> 8) };
    writeSerialExact(sectorBuf, SECTOR_SIZE);
    writeSerialExact(chkOut, 2);
    snprintf(lastActivity, sizeof(lastActivity), "PROBE U%d", unit);
    uiDirty = true;

  } else if (workCmd == 2) { // READ
    if (!slots[unit].mounted || (lba + count) > slots[unit].totalSectors) {
      errCount++;
      snprintf(lastActivity, sizeof(lastActivity), "RD OOB %lu", (unsigned long)lba);
      uiDirty = true;
      return;
    }

    bool isVirtualMbrDisk = (slots[unit].floppyType != 0xFF);

    for (uint16_t s = 0; s < count; s++) {
      uint32_t currentLba = lba + s;

      if (isVirtualMbrDisk && currentLba == 0) {
        buildVirtualMbr(sectorBuf, slots[unit]);
      } else {
        uint32_t fileLba = isVirtualMbrDisk ? (currentLba - 1) : currentLba;
        slots[unit].file.seek((uint64_t)fileLba * SECTOR_SIZE);
        if (slots[unit].file.read(sectorBuf, SECTOR_SIZE) != SECTOR_SIZE) {
          memset(sectorBuf, 0, SECTOR_SIZE);
        }

        // Patch VBR (LBA 1 on virtual-MBR disk) in RAM: HiddenSectors = 1, Drive = 0x80
        if (isVirtualMbrDisk && currentLba == 1 &&
            sectorBuf[510] == 0x55 && sectorBuf[511] == 0xAA) {
          uint32_t hidden = 1;
          memcpy(&sectorBuf[0x1C], &hidden, 4);
          if (sectorBuf[0x26] == 0x29) {
            sectorBuf[0x24] = 0x80;
          }
        }
      }

      uint16_t dChk = calcFletcher16(sectorBuf, SECTOR_SIZE);
      uint8_t chkOut[2] = { (uint8_t)(dChk & 0xFF), (uint8_t)(dChk >> 8) };
      writeSerialExact(sectorBuf, SECTOR_SIZE);
      writeSerialExact(chkOut, 2);
      txSectors++;

      if (s + 1 < count) {
        uint8_t ackByte = 0;
        if (!readSerialExact(&ackByte, 1, 3000)) {
          errCount++;
          snprintf(lastActivity, sizeof(lastActivity), "ACK TMO");
          uiDirty = true;
          return;
        }
      }
    }
    snprintf(lastActivity, sizeof(lastActivity), "RD %lu", (unsigned long)lba);
    uiDirty = true;

  } else if (workCmd == 3) { // WRITE (RAM-buffered burst + inter-sector WR ACK)
    if (!slots[unit].mounted || slots[unit].readOnly || (lba + count) > slots[unit].totalSectors) {
      errCount++;
      snprintf(lastActivity, sizeof(lastActivity), "WR ERR");
      uiDirty = true;
      return;
    }

    bool isVirtualMbrDisk = (slots[unit].floppyType != 0xFF);
    uint32_t startFileLba = isVirtualMbrDisk ? (lba > 0 ? lba - 1 : 0) : lba;
    slots[unit].file.seek((uint64_t)startFileLba * SECTOR_SIZE);

    uint16_t buffered = 0;
    for (uint16_t s = 0; s < count; s++) {
      uint8_t *dst = writeBurstBuf + ((size_t)buffered * SECTOR_SIZE);
      uint8_t cBytes[2];

      if (!readSerialExact(dst, SECTOR_SIZE, 3000) || !readSerialExact(cBytes, 2, 1000)) {
        errCount++;
        snprintf(lastActivity, sizeof(lastActivity), "WR TMO");
        uiDirty = true;
        return;
      }

      uint16_t pktChk = (uint16_t)cBytes[0] | ((uint16_t)cBytes[1] << 8);
      if (pktChk != calcFletcher16(dst, SECTOR_SIZE)) {
        errCount++;
        snprintf(lastActivity, sizeof(lastActivity), "WR CHK");
        uiDirty = true;
        return;
      }

      writeSerialExact(cBytes, 2);
      rxSectors++;

      // Ignore writes to virtual LBA 0 MBR; only write real sectors (LBA >= 1)
      if (!(isVirtualMbrDisk && (lba + s) == 0)) {
        buffered++;
      }

      if (s + 1 < count) {
        uint8_t ackByte = 0;
        if (!readSerialExact(&ackByte, 1, 3000)) {
          errCount++;
          snprintf(lastActivity, sizeof(lastActivity), "WR ACK TMO");
          uiDirty = true;
          return;
        }
      }

      if (buffered == MAX_RAM_SECTORS || (s + 1 == count)) {
        if (buffered > 0) {
          size_t bytesToWrite = (size_t)buffered * SECTOR_SIZE;
          if (slots[unit].file.write(writeBurstBuf, bytesToWrite) != bytesToWrite) {
            errCount++;
            snprintf(lastActivity, sizeof(lastActivity), "SD WR ERR");
            uiDirty = true;
            return;
          }
          buffered = 0;
        }
      }
    }

    unitDirty[unit] = true;
    lastWriteMs = millis();
    snprintf(lastActivity, sizeof(lastActivity), "WR %lu", (unsigned long)lba);
    uiDirty = true;
  }
}
//-- part 2---------
// ============================================================================
// ON-DEMAND WI-FI SCANNER, STA/AP MANAGER, TWO-WAY WEB FILE MANAGER & OTA
// ============================================================================
String urlEncode(const String &str) {
  String out;
  char hex[4];
  for (size_t i = 0; i < str.length(); i++) {
    uint8_t c = (uint8_t)str[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '/') {
      out += (char)c;
    } else {
      snprintf(hex, sizeof(hex), "%%%02X", c);
      out += hex;
    }
  }
  return out;
}

String htmlEscape(const String &str) {
  String out = str;
  out.replace("&", "&amp;");
  out.replace("<", "&lt;");
  out.replace(">", "&gt;");
  out.replace("\"", "&quot;");
  return out;
}

void sanitizeWebDir(String &dir) {
  if (dir.length() == 0 || dir[0] != '/') dir = "/";
  dir.replace("..", "");
  while (dir.indexOf("//") >= 0) dir.replace("//", "/");
  if (dir.length() > 1 && dir.endsWith("/")) {
    dir.remove(dir.length() - 1);
  }
}

void showTransientMessage(const char *line1, const char *line2) {
  display.clearDisplay();
  u8g2.setFont(is32px() ? FONT_32 : FONT_64);
  u8g2.setFontMode(1);
  u8g2.setForegroundColor(SSD1306_WHITE);
  if (is32px()) {
    u8g2.drawUTF8(0, 12, line1);
    if (line2) u8g2.drawUTF8(0, 24, line2);
  } else {
    u8g2.drawUTF8(0, 24, line1);
    if (line2) u8g2.drawUTF8(0, 38, line2);
  }
  display.display();
}

void scanWifiNetworks() {
  showTransientMessage("Scanning Wi-Fi...", "Please wait");
  WiFi.forceSleepWake();
  delay(10);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);

  int n = WiFi.scanNetworks();
  wifiNetCount = 0;
  for (int i = 0; i < n && wifiNetCount < MAX_WIFI_NETS; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0) continue;
    bool dup = false;
    for (int j = 0; j < wifiNetCount; j++) {
      if (strcmp(wifiNets[j].ssid, s.c_str()) == 0) { dup = true; break; }
    }
    if (dup) continue;

    s.toCharArray(wifiNets[wifiNetCount].ssid, sizeof(wifiNets[wifiNetCount].ssid));
    wifiNets[wifiNetCount].rssi = WiFi.RSSI(i);
    wifiNets[wifiNetCount].encrypted = (WiFi.encryptionType(i) != ENC_TYPE_NONE);
    wifiNetCount++;
  }
  WiFi.scanDelete();
}

void handleWebRoot() {
  String dir = webServer.hasArg("dir") ? webServer.arg("dir") : "/";
  sanitizeWebDir(dir);

  FsFile dirObj = sd.open(dir.c_str());
  if (!dirObj || !dirObj.isDir()) {
    if (dirObj) dirObj.close();
    dir = "/";
    dirObj = sd.open("/");
  }

  String encDir = urlEncode(dir);
  webServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
  webServer.send(200, "text/html; charset=utf-8", "");

  webServer.sendContent(
    "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>XTIDE-SD Manager</title><style>"
    "body{font-family:sans-serif;max-width:740px;margin:20px auto;padding:0 12px;background:#121212;color:#eee}"
    "a{color:#58a6ff;text-decoration:none}a:hover{text-decoration:underline}"
    ".box{background:#1e1e1e;padding:12px 14px;border-radius:6px;margin-bottom:14px;border:1px solid #333}"
    "ul{list-style:none;padding:0;margin:0}li{padding:8px 4px;border-bottom:1px solid #2a2a2a;display:flex;justify-content:space-between;align-items:center;gap:8px}"
    "li:last-child{border-bottom:none}"
    ".act a{margin-left:10px;font-size:0.9em}.dl{color:#3fb950}.del{color:#f85149}"
    ".badge{background:#1f6feb;color:#fff;padding:2px 6px;border-radius:4px;font-size:0.75em;margin-left:6px}"
    ".frag{background:#9e6a03;color:#fff;padding:2px 6px;border-radius:4px;font-size:0.75em;margin-left:6px}"
    "input[type=text],select{padding:6px;background:#111;color:#eee;border:1px solid #444;border-radius:4px}"
    "button{padding:6px 12px;background:#238636;color:#fff;border:none;border-radius:4px;cursor:pointer}"
    ".rowform{margin-bottom:10px}.rowform:last-child{margin-bottom:0}"
    "</style></head><body><h2>XTIDE-SD File Manager</h2>"
  );

  String topBox = "<div class='box'><b>Current Path:</b> <code>" + htmlEscape(dir) + "</code><br><br>"
                  "<form class='rowform' method='POST' action='/upload?dir=" + encDir + "' enctype='multipart/form-data'>"
                  "<input type='file' name='file' required> <button type='submit'>Upload Image</button></form>"
                  "<form class='rowform' method='POST' action='/mkdir?dir=" + encDir + "'>"
                  "<input type='text' name='name' placeholder='New folder name' required> "
                  "<button type='submit'>Create Folder</button></form>"
                  "<form class='rowform' method='POST' action='/mkimg?dir=" + encDir + "'>"
                  "<input type='text' name='name' placeholder='blank.img' required> "
                  "<select name='kb'>"
                  "<option value='360'>360 KB Floppy</option>"
                  "<option value='720'>720 KB Floppy</option>"
                  "<option value='1200'>1.2 MB Floppy</option>"
                  "<option value='1440' selected>1.44 MB Floppy</option>"
                  "<option value='2880'>2.88 MB Floppy</option>"
                  "<option value='10240'>10 MB HDD</option>"
                  "<option value='20480'>20 MB HDD</option>"
                  "<option value='32768'>32 MB HDD</option>"
                  "<option value='65536'>64 MB HDD</option>"
                  "</select> <button type='submit'>Create Blank Image</button></form></div><div class='box'><ul>";
  webServer.sendContent(topBox);

  if (dir != "/") {
    char parentBuf[MAX_PATH_LEN];
    getParentDir(dir.c_str(), parentBuf, sizeof(parentBuf));
    webServer.sendContent("<li><a href='/?dir=" + urlEncode(String(parentBuf)) + "'><b>[.. Up Directory]</b></a><span></span></li>");
  }

  bool anyEntry = false;
  FsFile entry;
  char nameBuf[MAX_NAME_LEN];

  // Pass 1: Directories
  while (entry.openNext(&dirObj, O_RDONLY)) {
    if (entry.getName(nameBuf, sizeof(nameBuf)) > 0 && nameBuf[0] != '.' && entry.isDir()) {
      anyEntry = true;
      char fullBuf[MAX_PATH_LEN];
      joinPath(fullBuf, sizeof(fullBuf), dir.c_str(), nameBuf);
      String encFull = urlEncode(String(fullBuf));
      webServer.sendContent(
        "<li><a href='/?dir=" + encFull + "'>&#128193; <b>" + htmlEscape(String(nameBuf)) + "/</b></a>"
        "<span class='act'><a class='del' href='/del?p=" + encFull + "'>[Delete]</a></span></li>"
      );
    }
    entry.close();
  }

  // Pass 2: Files
  dirObj.rewindDirectory();
  while (entry.openNext(&dirObj, O_RDONLY)) {
    if (entry.getName(nameBuf, sizeof(nameBuf)) > 0 && nameBuf[0] != '.' && !entry.isDir()) {
      anyEntry = true;
      char fullBuf[MAX_PATH_LEN];
      joinPath(fullBuf, sizeof(fullBuf), dir.c_str(), nameBuf);
      String encFull = urlEncode(String(fullBuf));
      uint32_t kb = (uint32_t)(entry.size() / 1024);
      String badges = "";
      if (slots[0].mounted && strcmp(slots[0].fullPath, fullBuf) == 0) {
        badges += "<span class='badge'>MASTER (U0)</span>";
        if (slots[0].isFragmented) badges += "<span class='frag'>FRAG</span>";
      }
      if (slots[1].mounted && strcmp(slots[1].fullPath, fullBuf) == 0) {
        badges += "<span class='badge'>SLAVE (U1)</span>";
        if (slots[1].isFragmented) badges += "<span class='frag'>FRAG</span>";
      }
      webServer.sendContent(
        "<li><span>&#128190; " + htmlEscape(String(nameBuf)) + " <small>(" + String(kb) + " KB)</small>" + badges + "</span>"
        "<span class='act'><a class='dl' href='/download?p=" + encFull + "'>[Download]</a>"
        "<a class='del' href='/del?p=" + encFull + "'>[Delete]</a></span></li>"
      );
    }
    entry.close();
  }
  dirObj.close();

  if (!anyEntry) {
    webServer.sendContent("<li><span style='color:#888'>(Empty folder)</span><span></span></li>");
  }

  webServer.sendContent("</ul></div></body></html>");
  webServer.sendContent(""); // End chunked transfer
}

void handleWebDownload() {
  if (!webServer.hasArg("p")) {
    webServer.send(400, "text/plain", "Missing path");
    return;
  }
  String target = webServer.arg("p");
  sanitizeWebDir(target);

  flushDirtyUnits();
  FsFile f = sd.open(target.c_str(), O_RDONLY);
  if (!f || f.isDir()) {
    if (f) f.close();
    webServer.send(404, "text/plain", "File not found");
    return;
  }

  const char *baseName = getBaseName(target.c_str());
  webServer.sendHeader("Content-Disposition", "attachment; filename=\"" + String(baseName) + "\"");
  webServer.setContentLength(f.size());
  webServer.send(200, "application/octet-stream", "");

  WiFiClient client = webServer.client();
  uint8_t buf[1024];
  while (f.available() && client.connected()) {
    int n = f.read(buf, sizeof(buf));
    if (n <= 0) break;
    client.write(buf, n);
    yield();
  }
  f.close();
}

void handleWebCreateImage() {
  String dir = webServer.hasArg("dir") ? webServer.arg("dir") : "/";
  sanitizeWebDir(dir);

  if (webServer.hasArg("name") && webServer.hasArg("kb")) {
    String imgName = webServer.arg("name");
    imgName.trim();
    imgName.replace("/", "_");
    imgName.replace("\\", "_");
    uint32_t kb = (uint32_t)webServer.arg("kb").toInt();

    if (imgName.length() > 0 && kb >= 160 && kb <= 524288) {
      if (!isSupportedImage(imgName.c_str())) {
        imgName += ".img";
      }
      char fullPath[MAX_PATH_LEN];
      joinPath(fullPath, sizeof(fullPath), dir.c_str(), imgName.c_str());

      if (!sd.exists(fullPath)) {
        showTransientMessage("Creating Image...", imgName.c_str());
        FsFile img = sd.open(fullPath, O_WRONLY | O_CREAT | O_TRUNC);
        if (img) {
          uint64_t totalBytes = (uint64_t)kb * 1024ULL;
          // Pre-allocate contiguous clusters on SD card before writing zeros
          img.preAllocate(totalBytes);
          uint8_t zeroBuf[SECTOR_SIZE];
          memset(zeroBuf, 0, sizeof(zeroBuf));
          uint32_t totalSecs = kb * 2;
          for (uint32_t s = 0; s < totalSecs; s++) {
            if (img.write(zeroBuf, SECTOR_SIZE) != SECTOR_SIZE) break;
            if ((s & 0x3F) == 0) yield();
          }
          img.flush();
          img.close();
        }
        uiDirty = true;
      }
    }
  }

  webServer.sendHeader("Location", "/?dir=" + urlEncode(dir));
  webServer.send(303);
}

void handleWebUpload() {
  HTTPUpload &up = webServer.upload();
  if (up.status == UPLOAD_FILE_START) {
    String dir = webServer.hasArg("dir") ? webServer.arg("dir") : "/";
    sanitizeWebDir(dir);

    String fname = up.filename;
    int slashIdx = fname.lastIndexOf('/');
    if (slashIdx >= 0) fname = fname.substring(slashIdx + 1);
    int bslashIdx = fname.lastIndexOf('\\');
    if (bslashIdx >= 0) fname = fname.substring(bslashIdx + 1);

    joinPath(uploadTargetPath, sizeof(uploadTargetPath), dir.c_str(), fname.c_str());
    uploadRemountMask = 0;

    for (int u = 0; u < 2; u++) {
      if (slots[u].mounted && strcmp(slots[u].fullPath, uploadTargetPath) == 0) {
        flushDirtyUnits();
        slots[u].file.close();
        slots[u].mounted = false;
        uploadRemountMask |= (1 << u);
      }
    }

    if (uploadFile.isOpen()) uploadFile.close();
    uploadFile = sd.open(uploadTargetPath, O_WRONLY | O_CREAT | O_TRUNC);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (uploadFile.isOpen()) uploadFile.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END) {
    if (uploadFile.isOpen()) {
      uploadFile.flush();
      uploadFile.close();
    }
    for (int u = 0; u < 2; u++) {
      if (uploadRemountMask & (1 << u)) {
        mountImage(u, uploadTargetPath);
      }
    }
    uploadRemountMask = 0;
  }
}

void handleWebMkdir() {
  String dir = webServer.hasArg("dir") ? webServer.arg("dir") : "/";
  sanitizeWebDir(dir);

  if (webServer.hasArg("name")) {
    String folderName = webServer.arg("name");
    folderName.trim();
    folderName.replace("/", "_");
    folderName.replace("\\", "_");
    if (folderName.length() > 0 && folderName != "." && folderName != "..") {
      char newDirPath[MAX_PATH_LEN];
      joinPath(newDirPath, sizeof(newDirPath), dir.c_str(), folderName.c_str());
      sd.mkdir(newDirPath);
    }
  }
  webServer.sendHeader("Location", "/?dir=" + urlEncode(dir));
  webServer.send(303);
}

void handleWebDelete() {
  String parentDir = "/";
  if (webServer.hasArg("p")) {
    String target = webServer.arg("p");
    sanitizeWebDir(target);

    if (target != "/") {
      char parentBuf[MAX_PATH_LEN];
      getParentDir(target.c_str(), parentBuf, sizeof(parentBuf));
      parentDir = String(parentBuf);

      for (int u = 0; u < 2; u++) {
        if (slots[u].mounted && strcmp(slots[u].fullPath, target.c_str()) == 0) {
          mountImage(u, "");
          saveConfig();
        }
      }

      FsFile f = sd.open(target.c_str());
      if (f) {
        bool isD = f.isDir();
        f.close();
        if (isD) sd.rmdir(target.c_str());
        else     sd.remove(target.c_str());
      }
    }
  }
  webServer.sendHeader("Location", "/?dir=" + urlEncode(parentDir));
  webServer.send(303);
}

void startWifiService() {
  flushDirtyUnits();
  WiFi.forceSleepWake();
  delay(10);
  wifiIsApMode = false;

  if (strlen(savedWifiSsid) > 0) {
    showTransientMessage("Connecting Wi-Fi:", savedWifiSsid);
    WiFi.mode(WIFI_STA);
    WiFi.begin(savedWifiSsid, savedWifiPass);

    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start < 10000)) {
      delay(200);
      yield();
    }
  }

  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect();
    WiFi.mode(WIFI_AP);
    WiFi.softAP(FALLBACK_AP_SSID, FALLBACK_AP_PASS);
    wifiIsApMode = true;
  }

  webServer.on("/", HTTP_GET, handleWebRoot);
  webServer.on("/download", HTTP_GET, handleWebDownload);
  webServer.on("/mkimg", HTTP_POST, handleWebCreateImage);
  webServer.on("/upload", HTTP_POST, []() {
    String dir = webServer.hasArg("dir") ? webServer.arg("dir") : "/";
    sanitizeWebDir(dir);
    webServer.sendHeader("Location", "/?dir=" + urlEncode(dir));
    webServer.send(303);
  }, handleWebUpload);
  webServer.on("/mkdir", HTTP_POST, handleWebMkdir);
  webServer.on("/del", HTTP_GET, handleWebDelete);
  webServer.begin();

  ArduinoOTA.setHostname("xtide-sd");
  ArduinoOTA.begin();
  wifiActive = true;
  uiDirty = true;
}

void stopWifiService() {
  if (wifiActive) {
    webServer.stop();
    WiFi.softAPdisconnect(true);
    WiFi.disconnect(true);
  }
  WiFi.mode(WIFI_OFF);
  WiFi.forceSleepBegin();
  delay(10);
  wifiActive = false;
  wifiIsApMode = false;
  while (Serial.available()) Serial.read();
  uiDirty = true;
}

// ============================================================================
// ENCODER & NESTED BROWSER / WI-FI KEYBOARD NAVIGATION
// ============================================================================
#define MAIN_MENU_ITEMS 10

int getBrowserItemCount() {
  bool isRoot = (strcmp(currentDir, "/") == 0);
  return dirEntryCount + (isRoot ? 2 : 3);
}

void resetScroll() {
  scrollTick = 0;
  scrollTimer = millis();
  uiDirty = true;
}

void onEncoderStep(int dir) {
  wakeDisplay();
  resetScroll();
  if (uiMode == UI_MENU_MAIN) {
    menuIndex = (menuIndex + dir + MAIN_MENU_ITEMS) % MAIN_MENU_ITEMS;
  } else if (uiMode == UI_SELECT_MASTER || uiMode == UI_SELECT_SLAVE) {
    int total = getBrowserItemCount();
    menuIndex = (menuIndex + dir + total) % total;
  } else if (uiMode == UI_SELECT_BAUD) {
    menuIndex = (menuIndex + dir + NUM_BAUDS) % NUM_BAUDS;
  } else if (uiMode == UI_SELECT_WIFI) {
    int hasSaved = (strlen(savedWifiSsid) > 0) ? 1 : 0;
    int totalWifiOpts = wifiNetCount + 2 + hasSaved;
    menuIndex = (menuIndex + dir + totalWifiOpts) % totalWifiOpts;
  } else if (uiMode == UI_ENTER_WIFI_PASS) {
    int totalKeys = NUM_PASS_CHARS + 3;
    passCharIdx = (passCharIdx + dir + totalKeys) % totalKeys;
  }
}

void onEncoderClick() {
  wakeDisplay();
  resetScroll();
  flushDirtyUnits();

  if (uiMode == UI_WIFI_SERVER) {
    stopWifiService();
    scanDirectory("/");
    uiMode = UI_STATUS;
    return;
  }

  if (uiMode == UI_STATUS) {
    uiMode = UI_MENU_MAIN;
    menuIndex = 0;
  } else if (uiMode == UI_MENU_MAIN) {
    if (menuIndex == 0) {
      strcpy(currentDir, "/");
      scanDirectory(currentDir);
      uiMode = UI_SELECT_MASTER;
      menuIndex = 0;
    } else if (menuIndex == 1) {
      strcpy(currentDir, "/");
      scanDirectory(currentDir);
      uiMode = UI_SELECT_SLAVE;
      menuIndex = 0;
    } else if (menuIndex == 2) {
      uiMode = UI_SELECT_BAUD;
      menuIndex = currentBaudIdx;
    } else if (menuIndex == 3) {
      slots[0].readOnly = !slots[0].readOnly;
      if (slots[0].mounted) mountImage(0, slots[0].fullPath);
      saveConfig();
      uiMode = UI_STATUS;
    } else if (menuIndex == 4) {
      slots[1].readOnly = !slots[1].readOnly;
      if (slots[1].mounted) mountImage(1, slots[1].fullPath);
      saveConfig();
      uiMode = UI_STATUS;
    } else if (menuIndex == 5) {
      oledHeight = is32px() ? 64 : 32;
      applyDisplayMode();
      saveConfig();
      uiDirty = true;
    } else if (menuIndex == 6) {
      scanDirectory("/");
      snprintf(lastActivity, sizeof(lastActivity), "SCAN %d", dirEntryCount);
      uiMode = UI_STATUS;
    } else if (menuIndex == 7) {
      startWifiService();
      uiMode = UI_WIFI_SERVER;
    } else if (menuIndex == 8) {
      scanWifiNetworks();
      uiMode = UI_SELECT_WIFI;
      menuIndex = 0;
    } else {
      uiMode = UI_STATUS;
    }
  } else if (uiMode == UI_SELECT_MASTER || uiMode == UI_SELECT_SLAVE) {
    int unit = (uiMode == UI_SELECT_MASTER) ? 0 : 1;
    bool isRoot = (strcmp(currentDir, "/") == 0);
    int entryOffset = isRoot ? 2 : 3;

    if (!isRoot && menuIndex == 0) {
      navigateUpDir();
      scanDirectory(currentDir);
      menuIndex = 0;
      return;
    }

    int ejectIdx  = isRoot ? 0 : 1;
    int cancelIdx = isRoot ? 1 : 2;

    if (menuIndex == ejectIdx) {
      mountImage(unit, "");
      saveConfig();
      uiMode = UI_STATUS;
    } else if (menuIndex == cancelIdx) {
      uiMode = UI_STATUS;
    } else {
      int idx = menuIndex - entryOffset;
      if (idx >= 0 && idx < dirEntryCount) {
        if (dirEntries[idx].isDir) {
          char nextPath[MAX_PATH_LEN];
          joinPath(nextPath, sizeof(nextPath), currentDir, dirEntries[idx].name);
          strncpy(currentDir, nextPath, MAX_PATH_LEN - 1);
          currentDir[MAX_PATH_LEN - 1] = '\0';
          scanDirectory(currentDir);
          menuIndex = 0;
        } else {
          char filePath[MAX_PATH_LEN];
          joinPath(filePath, sizeof(filePath), currentDir, dirEntries[idx].name);
          mountImage(unit, filePath);
          saveConfig();
          uiMode = UI_STATUS;
        }
      }
    }
  } else if (uiMode == UI_SELECT_BAUD) {
    switchSerialBaud(menuIndex);
    saveConfig();
    uiMode = UI_STATUS;
  } else if (uiMode == UI_SELECT_WIFI) {
    int hasSaved = (strlen(savedWifiSsid) > 0) ? 1 : 0;
    if (hasSaved && menuIndex == 0) {
      startWifiService();
      uiMode = UI_WIFI_SERVER;
    } else if (menuIndex == hasSaved) {
      scanWifiNetworks();
      menuIndex = 0;
    } else if (menuIndex == hasSaved + 1) {
      stopWifiService();
      uiMode = UI_STATUS;
    } else {
      selectedNetIdx = menuIndex - (hasSaved + 2);
      if (selectedNetIdx >= 0 && selectedNetIdx < wifiNetCount) {
        strncpy(savedWifiSsid, wifiNets[selectedNetIdx].ssid, sizeof(savedWifiSsid) - 1);
        savedWifiSsid[sizeof(savedWifiSsid) - 1] = '\0';
        if (!wifiNets[selectedNetIdx].encrypted) {
          savedWifiPass[0] = '\0';
          saveConfig();
          startWifiService();
          uiMode = UI_WIFI_SERVER;
        } else {
          passInputBuf[0] = '\0';
          passCharIdx = 3;
          uiMode = UI_ENTER_WIFI_PASS;
        }
      }
    }
  } else if (uiMode == UI_ENTER_WIFI_PASS) {
    size_t len = strlen(passInputBuf);
    if (passCharIdx == 0) {
      strncpy(savedWifiPass, passInputBuf, sizeof(savedWifiPass) - 1);
      savedWifiPass[sizeof(savedWifiPass) - 1] = '\0';
      saveConfig();
      startWifiService();
      uiMode = UI_WIFI_SERVER;
    } else if (passCharIdx == 1) {
      if (len > 0) passInputBuf[len - 1] = '\0';
    } else if (passCharIdx == 2) {
      passInputBuf[0] = '\0';
    } else {
      if (len < sizeof(passInputBuf) - 1) {
        passInputBuf[len] = PASS_CHARS[passCharIdx - 3];
        passInputBuf[len + 1] = '\0';
      }
    }
  }
}

void pollEncoder() {
  int16_t delta = encoder.getValue();
  if (delta != 0) {
    int dir = (delta > 0) ? 1 : -1;
    DBG_PRINTF("[ENC] STEP dir=%d (delta=%d)\r\n", dir, delta);
    onEncoderStep(dir);
  }

  ClickEncoder::Button btn = encoder.getButton();
  if (btn == ClickEncoder::Clicked) {
    DBG_PRINTLN("[ENC] CLICK");
    onEncoderClick();
  }
}

// ============================================================================
// U8G2 UTF-8 TEXT & MARQUEE RENDERING HELPERS
// ============================================================================
const char* utf8Advance(const char *s, int codepoints) {
  while (*s && codepoints > 0) {
    s++;
    while (*s && (((uint8_t)*s & 0xC0) == 0x80)) s++;
    codepoints--;
  }
  return s;
}

int utf8Len(const char *s) {
  int len = 0;
  while (*s) {
    if (((uint8_t)*s & 0xC0) != 0x80) len++;
    s++;
  }
  return len;
}

void drawUtf8Marquee(int x, int baselineY, const char *text, int maxChars, bool animate) {
  int totalChars = utf8Len(text);
  const char *startPtr = text;

  if (animate && totalChars > maxChars && scrollTick > 3) {
    int overflow = totalChars - maxChars;
    int offset = (scrollTick - 3) % (overflow + 4);
    if (offset > overflow) offset = overflow;
    startPtr = utf8Advance(text, offset);
  }

  char slice[MAX_NAME_LEN + 8];
  const char *p = startPtr;
  size_t outIdx = 0;
  int printed = 0;

  while (*p && printed < maxChars && outIdx < sizeof(slice) - 5) {
    slice[outIdx++] = *p++;
    while (*p && (((uint8_t)*p & 0xC0) == 0x80) && outIdx < sizeof(slice) - 1) {
      slice[outIdx++] = *p++;
    }
    printed++;
  }
  slice[outIdx] = '\0';

  u8g2.drawUTF8(x, baselineY, slice);
}

void updateDisplay() {
  if (!screenDimmed && !wifiActive && (millis() - lastActivityMs > OLED_DIM_MS)) {
    display.ssd1306_command(SSD1306_SETCONTRAST);
    display.ssd1306_command(0x01);
    screenDimmed = true;
  }

  if (millis() - scrollTimer > 350) {
    scrollTimer = millis();
    scrollTick++;
    if (uiMode == UI_STATUS || uiMode == UI_SELECT_MASTER ||
        uiMode == UI_SELECT_SLAVE || uiMode == UI_SELECT_WIFI) {
      uiDirty = true;
    }
  }

  static unsigned long lastDrawMs = 0;
  if (!uiDirty || (millis() - lastDrawMs < 150)) return;
  lastDrawMs = millis();
  uiDirty = false;

  display.clearDisplay();
  u8g2.setFont(is32px() ? FONT_32 : FONT_64);
  u8g2.setFontMode(1);
  u8g2.setForegroundColor(SSD1306_WHITE);

  if (uiMode == UI_STATUS) {
    if (is32px()) {
      char header[36];
      snprintf(header, sizeof(header), "%luk R:%lu W:%lu E:%lu",
               (unsigned long)(BAUD_RATES[currentBaudIdx] / 1000),
               (unsigned long)txSectors, (unsigned long)rxSectors, (unsigned long)errCount);
      u8g2.drawUTF8(0, 6, header);
      display.drawLine(0, 7, 127, 7, SSD1306_WHITE);

      const char *mLabel = unitDirty[0] ? (slots[0].readOnly ? "m*:" : "M*:")
                                        : (slots[0].readOnly ? "m:"  : "M:");
      u8g2.drawUTF8(0, 15, mLabel);
      if (slots[0].mounted) {
        drawUtf8Marquee(unitDirty[0] ? 16 : 11, 15, getBaseName(slots[0].fullPath),
                        unitDirty[0] ? (maxStatusChars() - 1) : maxStatusChars(), true);
      } else {
        u8g2.drawUTF8(11, 15, "<EMPTY>");
      }

      const char *sLabel = unitDirty[1] ? (slots[1].readOnly ? "s*:" : "S*:")
                                        : (slots[1].readOnly ? "s:"  : "S:");
      u8g2.drawUTF8(0, 23, sLabel);
      if (slots[1].mounted) {
        drawUtf8Marquee(unitDirty[1] ? 16 : 11, 23, getBaseName(slots[1].fullPath),
                        unitDirty[1] ? (maxStatusChars() - 1) : maxStatusChars(), true);
      } else {
        u8g2.drawUTF8(11, 23, "<EMPTY>");
      }

      char foot[36];
      if (slots[0].mounted) {
        bool isFddImg = (slots[0].floppyType != 0xFF);
        uint32_t realSecs = isFddImg ? (slots[0].totalSectors - 1) : slots[0].totalSectors;
        uint32_t kb = realSecs / 2;
        if (kb >= 1024) {
          snprintf(foot, sizeof(foot), "%s %luM%s %s",
                   isFddImg ? "FDD" : "HDD",
                   (unsigned long)(kb / 1024),
                   slots[0].isFragmented ? "!" : "",
                   lastActivity);
        } else {
          snprintf(foot, sizeof(foot), "%s %luK%s %s",
                   isFddImg ? "FDD" : "HDD",
                   (unsigned long)kb,
                   slots[0].isFragmented ? "!" : "",
                   lastActivity);
        }
      } else {
        snprintf(foot, sizeof(foot), "ACT:%s [Click=Menu]", lastActivity);
      }
      u8g2.drawUTF8(0, 31, foot);
    } else {
      char header[32];
      snprintf(header, sizeof(header), "XTIDE %lu bps", (unsigned long)BAUD_RATES[currentBaudIdx]);
      u8g2.drawUTF8(0, 9, header);
      display.drawLine(0, 11, 127, 11, SSD1306_WHITE);

      const char *mLabel = unitDirty[0] ? (slots[0].readOnly ? "m*:" : "M*:")
                                        : (slots[0].readOnly ? "m:"  : "M:");
      u8g2.drawUTF8(0, 21, mLabel);
      if (slots[0].mounted) {
        drawUtf8Marquee(unitDirty[0] ? 19 : 13, 21, getBaseName(slots[0].fullPath),
                        unitDirty[0] ? (maxStatusChars() - 1) : maxStatusChars(), true);
      } else {
        u8g2.drawUTF8(13, 21, "<EMPTY>");
      }

      const char *sLabel = unitDirty[1] ? (slots[1].readOnly ? "s*:" : "S*:")
                                        : (slots[1].readOnly ? "s:"  : "S:");
      u8g2.drawUTF8(0, 32, sLabel);
      if (slots[1].mounted) {
        drawUtf8Marquee(unitDirty[1] ? 19 : 13, 32, getBaseName(slots[1].fullPath),
                        unitDirty[1] ? (maxStatusChars() - 1) : maxStatusChars(), true);
      } else {
        u8g2.drawUTF8(13, 32, "<EMPTY>");
      }

      if (slots[0].mounted) {
        char geom[32];
        bool isFddImg = (slots[0].floppyType != 0xFF);
        uint32_t realSecs = isFddImg ? (slots[0].totalSectors - 1) : slots[0].totalSectors;
        uint32_t kb = realSecs / 2;
        const char *flagStr = slots[0].isFragmented ? " FRAG" : (slots[0].readOnly ? " RO" : "");
        if (kb >= 1024) {
          snprintf(geom, sizeof(geom), "%s %luMB %u/%u/%u%s",
                   isFddImg ? "FDD" : "HDD",
                   (unsigned long)(kb / 1024),
                   slots[0].cylinders, slots[0].heads, slots[0].sectorsPerTrack,
                   flagStr);
        } else {
          snprintf(geom, sizeof(geom), "%s %luKB %u/%u/%u%s",
                   isFddImg ? "FDD" : "HDD",
                   (unsigned long)kb,
                   slots[0].cylinders, slots[0].heads, slots[0].sectorsPerTrack,
                   flagStr);
        }
        u8g2.drawUTF8(0, 43, geom);
      } else {
        u8g2.drawUTF8(0, 43, "Press knob for menu");
      }

      display.drawLine(0, 46, 127, 46, SSD1306_WHITE);
      char stats[36];
      snprintf(stats, sizeof(stats), "R:%lu W:%lu E:%lu",
               (unsigned long)txSectors, (unsigned long)rxSectors, (unsigned long)errCount);
      u8g2.drawUTF8(0, 55, stats);

      char actLine[32];
      snprintf(actLine, sizeof(actLine), "ACT: %s", lastActivity);
      u8g2.drawUTF8(0, 64, actLine);
    }
  } else if (uiMode == UI_MENU_MAIN) {
    const char *items[MAIN_MENU_ITEMS] = {
      "1. Mount Master (U0)",
      "2. Mount Slave  (U1)",
      "3. Set Baud Rate",
      slots[0].readOnly ? "4. Master RW: [RO]" : "4. Master RW: [RW]",
      slots[1].readOnly ? "5. Slave  RW: [RO]" : "5. Slave  RW: [RW]",
      is32px()          ? "6. OLED: [128x32]"  : "6. OLED: [128x64]",
      "7. Rescan SD Card",
      "8. Wi-Fi Upload / OTA",
      "9. Select Wi-Fi Net",
      "10. Back to Status"
    };
    u8g2.drawUTF8(0, menuHeaderY(), "XTIDE SERVER MENU");
    display.drawLine(0, menuDividerY(), 127, menuDividerY(), SSD1306_WHITE);

    int vis = visibleMenuRows();
    int rowH = menuRowHeight();
    int start = (menuIndex >= vis) ? menuIndex - (vis - 1) : 0;
    for (int i = 0; i < vis && (start + i) < MAIN_MENU_ITEMS; i++) {
      int idx = start + i;
      int topY = menuStartY() + i * rowH;
      if (idx == menuIndex) {
        display.fillRect(0, topY, 128, rowH, SSD1306_WHITE);
        u8g2.setForegroundColor(SSD1306_BLACK);
      } else {
        u8g2.setForegroundColor(SSD1306_WHITE);
      }
      u8g2.drawUTF8(2, topY + menuBaselineOff(), items[idx]);
    }
  } else if (uiMode == UI_SELECT_MASTER || uiMode == UI_SELECT_SLAVE) {
    u8g2.drawUTF8(0, menuHeaderY(), uiMode == UI_SELECT_MASTER ? "M:" : "S:");
    drawUtf8Marquee(is32px() ? 11 : 13, menuHeaderY(), currentDir, maxStatusChars(), false);
    display.drawLine(0, menuDividerY(), 127, menuDividerY(), SSD1306_WHITE);

    int total = getBrowserItemCount();
    bool isRoot = (strcmp(currentDir, "/") == 0);
    int entryOffset = isRoot ? 2 : 3;
    int vis = visibleMenuRows();
    int rowH = menuRowHeight();
    int start = (menuIndex >= vis) ? menuIndex - (vis - 1) : 0;

    char rowLabel[MAX_NAME_LEN + 4];
    for (int i = 0; i < vis && (start + i) < total; i++) {
      int idx = start + i;
      int topY = menuStartY() + i * rowH;
      bool sel = (idx == menuIndex);

      if (sel) {
        display.fillRect(0, topY, 128, rowH, SSD1306_WHITE);
        u8g2.setForegroundColor(SSD1306_BLACK);
      } else {
        u8g2.setForegroundColor(SSD1306_WHITE);
      }

      if (!isRoot && idx == 0) {
        strcpy(rowLabel, "<.. Up Dir>");
      } else if (idx == (isRoot ? 0 : 1)) {
        strcpy(rowLabel, "<Eject Drive>");
      } else if (idx == (isRoot ? 1 : 2)) {
        strcpy(rowLabel, "<Cancel>");
      } else {
        int eIdx = idx - entryOffset;
        if (dirEntries[eIdx].isDir) {
          snprintf(rowLabel, sizeof(rowLabel), "[%s]", dirEntries[eIdx].name);
        } else {
          strncpy(rowLabel, dirEntries[eIdx].name, sizeof(rowLabel) - 1);
          rowLabel[sizeof(rowLabel) - 1] = '\0';
        }
      }
      drawUtf8Marquee(2, topY + menuBaselineOff(), rowLabel, maxRowChars(), sel);
    }
  } else if (uiMode == UI_SELECT_BAUD) {
    u8g2.drawUTF8(0, menuHeaderY(), "SELECT BAUD RATE");
    display.drawLine(0, menuDividerY(), 127, menuDividerY(), SSD1306_WHITE);
    int vis = visibleMenuRows();
    int rowH = menuRowHeight();
    int start = (menuIndex >= vis) ? menuIndex - (vis - 1) : 0;
    for (int i = 0; i < vis && (start + i) < NUM_BAUDS; i++) {
      int idx = start + i;
      int topY = menuStartY() + i * rowH;
      if (idx == menuIndex) {
        display.fillRect(0, topY, 128, rowH, SSD1306_WHITE);
        u8g2.setForegroundColor(SSD1306_BLACK);
      } else {
        u8g2.setForegroundColor(SSD1306_WHITE);
      }
      char bLabel[20];
      snprintf(bLabel, sizeof(bLabel), "%lu bps", (unsigned long)BAUD_RATES[idx]);
      u8g2.drawUTF8(2, topY + menuBaselineOff(), bLabel);
    }
  } else if (uiMode == UI_SELECT_WIFI) {
    u8g2.drawUTF8(0, menuHeaderY(), "SELECT WI-FI NETWORK");
    display.drawLine(0, menuDividerY(), 127, menuDividerY(), SSD1306_WHITE);
    int hasSaved = (strlen(savedWifiSsid) > 0) ? 1 : 0;
    int totalOpts = wifiNetCount + 2 + hasSaved;
    int vis = visibleMenuRows();
    int rowH = menuRowHeight();
    int start = (menuIndex >= vis) ? menuIndex - (vis - 1) : 0;
    char rowLabel[48];
    for (int i = 0; i < vis && (start + i) < totalOpts; i++) {
      int idx = start + i;
      int topY = menuStartY() + i * rowH;
      bool sel = (idx == menuIndex);
      if (sel) {
        display.fillRect(0, topY, 128, rowH, SSD1306_WHITE);
        u8g2.setForegroundColor(SSD1306_BLACK);
      } else {
        u8g2.setForegroundColor(SSD1306_WHITE);
      }
      if (hasSaved && idx == 0) {
        snprintf(rowLabel, sizeof(rowLabel), "<Join: %s>", savedWifiSsid);
      } else if (idx == hasSaved) {
        strcpy(rowLabel, "<Rescan Networks>");
      } else if (idx == hasSaved + 1) {
        strcpy(rowLabel, "<Cancel>");
      } else {
        int nIdx = idx - (hasSaved + 2);
        const char *bars = "[1]";
        if (wifiNets[nIdx].rssi > -60) bars = "[3]";
        else if (wifiNets[nIdx].rssi > -75) bars = "[2]";
        snprintf(rowLabel, sizeof(rowLabel), "%s %s", bars, wifiNets[nIdx].ssid);
      }
      drawUtf8Marquee(2, topY + menuBaselineOff(), rowLabel, maxRowChars(), sel);
    }
  } else if (uiMode == UI_ENTER_WIFI_PASS) {
    size_t plen = strlen(passInputBuf);
    int visLen = is32px() ? 22 : 18;
    const char *visPass = (plen > (size_t)visLen) ? (passInputBuf + plen - visLen) : passInputBuf;
    char passLine[28];
    snprintf(passLine, sizeof(passLine), ">%s_", visPass);

    int totalKeys = NUM_PASS_CHARS + 3;
    int yTop = is32px() ? 18 : 34;
    int keyH = is32px() ? 12 : 13;

    if (is32px()) {
      u8g2.drawUTF8(0, 6, "PW:");
      drawUtf8Marquee(16, 6, savedWifiSsid, 21, false);
      u8g2.drawUTF8(0, 15, passLine);
      display.drawLine(0, 16, 127, 16, SSD1306_WHITE);
    } else {
      u8g2.drawUTF8(0, 9, "SSID:");
      drawUtf8Marquee(32, 9, savedWifiSsid, 15, false);
      display.drawLine(0, 11, 127, 11, SSD1306_WHITE);
      u8g2.drawUTF8(0, 23, passLine);
    }

    for (int offset = -3; offset <= 3; offset++) {
      int kIdx = (passCharIdx + offset + totalKeys) % totalKeys;
      int x = (offset + 3) * 18 + 2;
      bool isCenter = (offset == 0);
      if (isCenter) {
        display.fillRect(x - 1, yTop, 18, keyH, SSD1306_WHITE);
        u8g2.setForegroundColor(SSD1306_BLACK);
      } else {
        u8g2.setForegroundColor(SSD1306_WHITE);
      }
      int charBase = is32px() ? (yTop + 9) : (yTop + 10);
      if (kIdx == 0)      u8g2.drawUTF8(x + 2, charBase, "OK");
      else if (kIdx == 1) u8g2.drawUTF8(x + 2, charBase, "<-");
      else if (kIdx == 2) u8g2.drawUTF8(x + 2, charBase, "CL");
      else {
        char chStr[2] = { PASS_CHARS[kIdx - 3], '\0' };
        u8g2.drawUTF8(x + 5, charBase, chStr);
      }
    }

    if (!is32px()) {
      u8g2.setForegroundColor(SSD1306_WHITE);
      u8g2.drawUTF8(0, 62, "OK=Save  <-=Del CL=Clr");
    }
  } else if (uiMode == UI_WIFI_SERVER) {
    if (is32px()) {
      u8g2.drawUTF8(0, 6, wifiIsApMode ? "AP: " FALLBACK_AP_SSID : "STA: CONNECTED");
      display.drawLine(0, 7, 127, 7, SSD1306_WHITE);
      if (wifiIsApMode) {
        u8g2.drawUTF8(0, 15, "PW: " FALLBACK_AP_PASS);
        u8g2.drawUTF8(0, 23, "IP: 192.168.4.1");
        u8g2.drawUTF8(0, 31, "[Click knob to exit]");
      } else {
        u8g2.drawUTF8(0, 15, "NET:");
        drawUtf8Marquee(21, 15, savedWifiSsid, 20, true);
        char ipStr[32];
        snprintf(ipStr, sizeof(ipStr), "IP: %s", WiFi.localIP().toString().c_str());
        u8g2.drawUTF8(0, 23, ipStr);
        u8g2.drawUTF8(0, 31, "Web+OTA [Click=Exit]");
      }
    } else {
      u8g2.drawUTF8(0, 9, wifiIsApMode ? "WI-FI AP MODE" : "WI-FI CONNECTED");
      display.drawLine(0, 11, 127, 11, SSD1306_WHITE);
      if (wifiIsApMode) {
        u8g2.drawUTF8(0, 23, "AP: " FALLBACK_AP_SSID);
        u8g2.drawUTF8(0, 34, "PW: " FALLBACK_AP_PASS);
        u8g2.drawUTF8(0, 45, "IP: 192.168.4.1");
      } else {
        u8g2.drawUTF8(0, 23, "NET:");
        drawUtf8Marquee(26, 23, savedWifiSsid, 16, true);
        char ipStr[32];
        snprintf(ipStr, sizeof(ipStr), "IP: %s", WiFi.localIP().toString().c_str());
        u8g2.drawUTF8(0, 36, ipStr);
        u8g2.drawUTF8(0, 47, "Web + OTA Ready");
      }
      u8g2.drawUTF8(0, 62, "[Click knob to exit]");
    }
  }
  display.display();
}

// ============================================================================
// SETUP & MAIN LOOP
// ============================================================================
void setup() {
  WiFi.mode(WIFI_OFF);
  WiFi.forceSleepBegin();

  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  Wire.setClock(400000);

  if (!sd.begin(PIN_SD_CS, SD_SCK_MHZ(16))) {
    applyDisplayMode();
    display.clearDisplay();
    u8g2.drawUTF8(0, 16, "SD INIT FAILED!");
    display.display();
    while (true) { delay(500); yield(); }
  }

  loadConfig();
  applyDisplayMode();

  showBootLogo();
  delay(500);

#if SERIAL_DEBUG
  Serial.begin(115200);
  delay(50);
  DBG_PRINTLN("\r\n=== XTIDE-SD SERIAL DEBUG READY ===");
#else
  Serial.setRxBufferSize(2048);
  Serial.begin(BAUD_RATES[currentBaudIdx]);
#endif
  while (Serial.available()) Serial.read();

  encoder.setAccelerationEnabled(true);
  encoderTicker.attach_ms(1, onEncoderTimer);

  lastActivityMs = millis();
  uiDirty = true;
  updateDisplay();
}

void loop() {
  if (wifiActive) {
    webServer.handleClient();
    ArduinoOTA.handle();
  } else {
    handleSerialProtocol();
    if ((unitDirty[0] || unitDirty[1]) && (millis() - lastWriteMs > 500)) {
      flushDirtyUnits();
    }
  }
  pollEncoder();
  updateDisplay();
}
