#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

#define SECTOR_SIZE 512

enum {
    CMD_INQUIRY      = 0xA0,
    CMD_READ_SECTOR  = 0xA2,
    CMD_WRITE_SECTOR = 0xA3
};

static uint16_t fletcher16(const uint8_t *b, size_t n) {
    uint32_t a = 0xFFFF, c = 0xFFFF;
    int wlen = (int)(n / 2);
    for (int t = 0; t < wlen; t++) {
        uint16_t w = (uint16_t)b[t * 2] | ((uint16_t)b[t * 2 + 1] << 8);
        a += w;
        c += a;
    }
    a = (a & 0xFFFF) + (a >> 16);
    c = (c & 0xFFFF) + (c >> 16);
    a = (a & 0xFFFF) + (a >> 16);
    c = (c & 0xFFFF) + (c >> 16);
    return (uint16_t)(((a & 0xFF) << 8) ^ (a & 0xFF00)) + (((c & 0xFF00) >> 8) ^ (c & 0xFF));
}

static speed_t to_speed(int baud) {
    switch (baud) {
        case 2400: return B2400; case 4800: return B4800; case 9600: return B9600;
        case 19200: return B19200; case 38400: return B38400; case 57600: return B57600;
        case 115200: return B115200; case 230400: return B230400;
#ifdef B460800
        case 460800: return B460800;
#endif
        default: return 0;
    }
}

static int open_port(const char *dev, int baud) {
    speed_t sp = to_speed(baud);
    if (!sp) return -1;
    int fd = open(dev, O_RDWR | O_NOCTTY);
    if (fd < 0) { perror("open"); return -1; }

    struct termios tty;
    tcgetattr(fd, &tty);
    cfmakeraw(&tty);
    tty.c_cflag |= (CLOCAL | CREAD | CS8);
    tty.c_cflag &= ~(PARENB | CSTOPB | CRTSCTS);
    tty.c_lflag &= ~ECHO;
    cfsetispeed(&tty, sp);
    cfsetospeed(&tty, sp);
    tcsetattr(fd, TCSAFLUSH, &tty);

    fcntl(fd, F_SETFL, O_NONBLOCK);
    uint8_t junk[256];
    while (read(fd, junk, sizeof(junk)) > 0) {}
    fcntl(fd, F_SETFL, 0);
    return fd;
}

static bool write_all(int fd, const uint8_t *b, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t r = write(fd, b + off, n - off);
        if (r < 0) { if (errno == EINTR) continue; return false; }
        off += (size_t)r;
    }
    tcdrain(fd);
    return true;
}

static bool read_exact(int fd, uint8_t *b, size_t n, int ms) {
    size_t off = 0;
    while (off < n) {
        fd_set rf; FD_ZERO(&rf); FD_SET(fd, &rf);
        struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
        if (select(fd + 1, &rf, NULL, NULL, &tv) <= 0) return false;
        ssize_t r = read(fd, b + off, n - off);
        if (r <= 0) return false;
        off += (size_t)r;
    }
    return true;
}

static void send_cmd(int fd, uint8_t cmd, uint8_t drvHead, uint8_t cnt, uint8_t b3, uint8_t b4, uint8_t b5) {
    uint8_t h[8] = { cmd, drvHead, cnt, b3, b4, b5, 0, 0 };
    uint16_t c = fletcher16(h, 6);
    h[6] = c & 0xFF; h[7] = c >> 8;
    write_all(fd, h, 8);
}

static bool xub_read_sectors(int fd, int unit, bool lbaMode, uint32_t lba,
                             uint16_t heads, uint16_t spt, uint8_t count, uint8_t *outBuf) {
    uint8_t drvHead = (unit ? 0xB0 : 0xA0) | (lbaMode ? 0x40 : 0x00);
    if (lbaMode) {
        drvHead |= (lba >> 24) & 0x0F;
        send_cmd(fd, CMD_READ_SECTOR, drvHead, count, lba & 0xFF, (lba >> 8) & 0xFF, (lba >> 16) & 0xFF);
    } else {
        uint8_t  sec  = (uint8_t)((lba % spt) + 1);
        uint32_t tmp  = lba / spt;
        uint8_t  head = (uint8_t)(tmp % heads);
        uint16_t cyl  = (uint16_t)(tmp / heads);
        drvHead |= (head & 0x0F);
        send_cmd(fd, CMD_READ_SECTOR, drvHead, count, sec, cyl & 0xFF, (cyl >> 8) & 0xFF);
    }

    for (int s = 0; s < count; s++) {
        uint8_t cb[2];
        if (!read_exact(fd, outBuf + s * SECTOR_SIZE, SECTOR_SIZE, 2500) || !read_exact(fd, cb, 2, 500)) {
            printf("  [ERR] Timeout reading sector %d/%d at LBA %u\n", s + 1, count, lba + s);
            return false;
        }
        uint16_t rxChk = (uint16_t)cb[0] | ((uint16_t)cb[1] << 8);
        uint16_t exChk = fletcher16(outBuf + s * SECTOR_SIZE, SECTOR_SIZE);
        if (rxChk != exChk) {
            printf("  [ERR] Checksum mismatch on sector %d/%d (got 0x%04X, expected 0x%04X)\n",
                   s + 1, count, rxChk, exChk);
            return false;
        }
        if (s + 1 < count) {
            uint8_t rem = (uint8_t)(count - 1 - s);
            if (!write_all(fd, &rem, 1)) return false;
        }
    }
    return true;
}

static void decode_ata_string(const uint8_t *sec, int wordOff, int words, char *out) {
    for (int i = 0; i < words * 2; i += 2) {
        out[i]     = (char)sec[wordOff * 2 + i + 1];
        out[i + 1] = (char)sec[wordOff * 2 + i];
    }
    out[words * 2] = '\0';
}

static bool is_valid_bpb(const uint8_t *sec) {
    uint16_t bps = (uint16_t)sec[11] | ((uint16_t)sec[12] << 8);
    uint8_t  spc = sec[13];
    uint8_t  fats = sec[16];
    return (sec[0] == 0xEB || sec[0] == 0xE9) && (bps == 512) && (spc > 0) && (fats >= 1 && fats <= 2);
}

int main(int argc, char **argv) {
    const char *port = "/dev/ttyS0";
    int baud = 9600;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) port = argv[++i];
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) baud = atoi(argv[++i]);
        else if (argv[i][0] == '/') port = argv[i];
    }

    printf("=== XTIDE Universal BIOS (XUB) Full DOS Boot Emulator ===\n");
    printf("Port: %s @ %d baud\n\n", port, baud);

    int fd = open_port(port, baud);
    if (fd < 0) return 1;

    // 1. XUB INQUIRY
    uint16_t packedPortBaud = 0x0CFE;
    printf("[1] XUB INQUIRY (0xA0) -> Master (0xA0)...\n");
    send_cmd(fd, CMD_INQUIRY, 0xA0, 1, 0x01, packedPortBaud & 0xFF, packedPortBaud >> 8);

    uint8_t idSec[SECTOR_SIZE], idChk[2];
    if (!read_exact(fd, idSec, SECTOR_SIZE, 1500) || !read_exact(fd, idChk, 2, 500)) {
        printf("  [FAIL] No response from Master!\n");
        close(fd);
        return 1;
    }
    if (((uint16_t)idChk[0] | ((uint16_t)idChk[1] << 8)) != fletcher16(idSec, SECTOR_SIZE)) {
        printf("  [FAIL] Identify Fletcher-16 mismatch!\n");
        close(fd);
        return 1;
    }

    uint16_t *w = (uint16_t *)idSec;
    char model[41];
    decode_ata_string(idSec, 27, 20, model);
    uint16_t cyls = w[1], heads = w[3], spt = w[6];
    uint32_t lbaSectors = (uint32_t)w[60] | ((uint32_t)w[61] << 16);
    uint8_t bFlagsHigh = (uint8_t)(w[158] << 1);
    bool isFloppy = (bFlagsHigh & 0x10) != 0;
    bool useLba   = (!isFloppy) && ((w[49] & 0x0200) != 0);

    printf("  [OK] Detected %s: '%s' (CHS=%u/%u/%u, Mode=%s, bFlagsHigh=0x%02X)\n",
           isFloppy ? "FLOPPY" : "HDD", model, cyls, heads, spt,
           useLba ? "LBA28" : "CHS", bFlagsHigh);

    // 2. Read Sector 0 (MBR for HDD, or VBR for Floppy)
    printf("\n[2] Reading Sector 0 (INT 13h Boot Sector)...\n");
    uint8_t sec0[SECTOR_SIZE];
    if (!xub_read_sectors(fd, 0, false, 0, heads, spt, 1, sec0)) {
        close(fd);
        return 1;
    }
    uint16_t sig0 = (uint16_t)sec0[510] | ((uint16_t)sec0[511] << 8);
    printf("  [OK] Sector 0 Boot Signature: 0x%04X %s\n", sig0, sig0 == 0xAA55 ? "(VALID)" : "(INVALID)");

    uint32_t vbrLba = 0;
    uint8_t vbr[SECTOR_SIZE];

    if (isFloppy || is_valid_bpb(sec0)) {
        printf("  [INFO] Sector 0 contains a valid FAT BPB directly (Superfloppy / Floppy layout)\n");
        memcpy(vbr, sec0, SECTOR_SIZE);
        vbrLba = 0;
    } else {
        printf("  [INFO] Parsing MBR Partition Table...\n");
        for (int p = 0; p < 4; p++) {
            uint8_t *pe = sec0 + 0x1BE + p * 16;
            uint8_t bootFlag = pe[0], partType = pe[4];
            uint32_t startLba = (uint32_t)pe[8] | ((uint32_t)pe[9] << 8) | ((uint32_t)pe[10] << 16) | ((uint32_t)pe[11] << 24);
            uint32_t numSecs  = (uint32_t)pe[12] | ((uint32_t)pe[13] << 8) | ((uint32_t)pe[14] << 16) | ((uint32_t)pe[15] << 24);
            if (partType != 0) {
                printf("       Partition %d: boot=0x%02X type=0x%02X startLBA=%u sectors=%u (%.1f MB)\n",
                       p + 1, bootFlag, partType, startLba, numSecs, (numSecs * 512.0) / (1024.0 * 1024.0));
                if (vbrLba == 0 || bootFlag == 0x80) vbrLba = startLba;
            }
        }
        if (vbrLba == 0) {
            printf("  [FAIL] No bootable partition found in MBR!\n");
            close(fd);
            return 1;
        }
        printf("\n[3] Reading Partition VBR at LBA %u...\n", vbrLba);
        if (!xub_read_sectors(fd, 0, useLba, vbrLba, heads, spt, 1, vbr)) {
            close(fd);
            return 1;
        }
    }

    // 3. Parse FAT BPB & Read Root Directory (Emulating IO.SYS / IBMBIO.COM lookup)
    char oem[9]; memcpy(oem, vbr + 3, 8); oem[8] = '\0';
    uint16_t rsvdSecs   = (uint16_t)vbr[14] | ((uint16_t)vbr[15] << 8);
    uint8_t  numFats    = vbr[16];
    uint16_t rootEnts   = (uint16_t)vbr[17] | ((uint16_t)vbr[18] << 8);
    uint16_t fatSecs    = (uint16_t)vbr[22] | ((uint16_t)vbr[23] << 8);
    uint8_t  secPerClus = vbr[13];
    uint8_t  bpbDrvNum  = isFloppy ? vbr[36] : vbr[64];

    uint32_t rootLba    = vbrLba + rsvdSecs + (uint32_t)numFats * fatSecs;
    uint32_t rootSecs   = ((uint32_t)rootEnts * 32 + 511) / 512;
    uint32_t dataLba    = rootLba + rootSecs;

    printf("\n[4] DOS BPB & Root Directory Scan:\n");
    printf("  [OK] OEM='%s' | BPB DriveNum=0x%02X | RootDir LBA=%u (%u sectors)\n",
           oem, bpbDrvNum, rootLba, rootSecs);

    uint8_t dirSecsToRead = (rootSecs > 4) ? 4 : (uint8_t)rootSecs;
    uint8_t dirBuf[SECTOR_SIZE * 4];
    if (!xub_read_sectors(fd, 0, useLba, rootLba, heads, spt, dirSecsToRead, dirBuf)) {
        close(fd);
        return 1;
    }

    uint16_t bootFileCluster = 0;
    char bootFileName[13] = "";
    printf("  [OK] Root Directory Entries:\n");
    for (int i = 0; i < dirSecsToRead * 16; i++) {
        uint8_t *de = dirBuf + i * 32;
        if (de[0] == 0x00) break;
        if (de[0] == 0xE5 || (de[11] & 0x08) || (de[11] == 0x0F)) continue;
        char fname[13];
        snprintf(fname, sizeof(fname), "%.8s.%.3s", de, de + 8);
        uint32_t fsize = (uint32_t)de[28] | ((uint32_t)de[29] << 8) | ((uint32_t)de[30] << 16) | ((uint32_t)de[31] << 24);
        uint16_t clus  = (uint16_t)de[26] | ((uint16_t)de[27] << 8);
        printf("       - %-12s  %8u bytes  (start cluster %u)\n", fname, fsize, clus);

        if (bootFileCluster == 0 && clus >= 2 &&
            (!strncmp((char*)de, "IO      SYS", 11) || !strncmp((char*)de, "IBMBIO  COM", 11))) {
            bootFileCluster = clus;
            strcpy(bootFileName, fname);
        }
    }

    // 4. Emulate DOS Bootloader Streaming the Kernel (IO.SYS / IBMBIO.COM)
    if (bootFileCluster >= 2) {
        uint32_t kernelLba = dataLba + (uint32_t)(bootFileCluster - 2) * secPerClus;
        uint8_t burst = (secPerClus > 8) ? 8 : secPerClus;
        if (burst < 4) burst = 4;
        printf("\n[5] Emulating DOS Kernel Burst Load ('%s' @ LBA %u, %u sectors)...\n",
               bootFileName, kernelLba, burst);
        uint8_t kernBuf[SECTOR_SIZE * 8];
        if (xub_read_sectors(fd, 0, useLba, kernelLba, heads, spt, burst, kernBuf)) {
            printf("  [PASS] Full DOS boot chain verified end-to-end (%u-sector burst OK)!\n", burst);
        }
    } else {
        printf("\n  [WARN] No IO.SYS or IBMBIO.COM found in first %u root sectors.\n", dirSecsToRead);
    }

    close(fd);
    return 0;
}
