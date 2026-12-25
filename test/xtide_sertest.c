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
#include <time.h>
#include <unistd.h>

#define SECTOR_SIZE 512

enum {
    CMD_INQUIRY      = 0xA0,
    CMD_READ_SECTOR  = 0xA2,
    CMD_WRITE_SECTOR = 0xA3
};

typedef struct {
    int fd;
    int unit;
    bool isFloppy;
    bool useLba;
    uint16_t cyls;
    uint16_t heads;
    uint16_t spt;
    uint32_t totalSectors;

    // FAT BPB parameters
    bool hasFat;
    bool isFat16;
    uint32_t vbrLba;
    uint16_t rsvdSecs;
    uint8_t  numFats;
    uint16_t rootEnts;
    uint16_t fatSecs;
    uint8_t  secPerClus;
    uint32_t fatLba;
    uint32_t rootLba;
    uint32_t rootSecs;
    uint32_t dataLba;
    uint32_t totalClusters;
} DriveCtx;

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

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

static void build_cmd_addr(const DriveCtx *ctx, uint8_t cmd, uint32_t lba, uint8_t count) {
    uint8_t drvHead = (ctx->unit ? 0xB0 : 0xA0) | (ctx->useLba ? 0x40 : 0x00);
    if (ctx->useLba) {
        drvHead |= (lba >> 24) & 0x0F;
        send_cmd(ctx->fd, cmd, drvHead, count, lba & 0xFF, (lba >> 8) & 0xFF, (lba >> 16) & 0xFF);
    } else {
        uint8_t  sec  = (uint8_t)((lba % ctx->spt) + 1);
        uint32_t tmp  = lba / ctx->spt;
        uint8_t  head = (uint8_t)(tmp % ctx->heads);
        uint16_t cyl  = (uint16_t)(tmp / ctx->heads);
        drvHead |= (head & 0x0F);
        send_cmd(ctx->fd, cmd, drvHead, count, sec, cyl & 0xFF, (cyl >> 8) & 0xFF);
    }
}

static bool xub_read_sectors(const DriveCtx *ctx, uint32_t lba, uint8_t count, uint8_t *outBuf, bool quiet) {
    build_cmd_addr(ctx, CMD_READ_SECTOR, lba, count);
    for (int s = 0; s < count; s++) {
        uint8_t cb[2];
        if (!read_exact(ctx->fd, outBuf + s * SECTOR_SIZE, SECTOR_SIZE, 2500) || !read_exact(ctx->fd, cb, 2, 500)) {
            if (!quiet) printf("  [ERR] Read timeout at sector %d/%d (LBA %u)\n", s + 1, count, lba + s);
            return false;
        }
        uint16_t rxChk = (uint16_t)cb[0] | ((uint16_t)cb[1] << 8);
        uint16_t exChk = fletcher16(outBuf + s * SECTOR_SIZE, SECTOR_SIZE);
        if (rxChk != exChk) {
            if (!quiet) printf("  [ERR] Read checksum mismatch at sector %d/%d (got 0x%04X, expected 0x%04X)\n",
                               s + 1, count, rxChk, exChk);
            return false;
        }
        if (s + 1 < count) {
            uint8_t rem = (uint8_t)(count - 1 - s);
            if (!write_all(ctx->fd, &rem, 1)) return false;
        }
    }
    return true;
}

static bool xub_write_sectors(const DriveCtx *ctx, uint32_t lba, uint8_t count, const uint8_t *inBuf, bool quiet) {
    build_cmd_addr(ctx, CMD_WRITE_SECTOR, lba, count);
    for (int s = 0; s < count; s++) {
        const uint8_t *secPtr = inBuf + s * SECTOR_SIZE;
        uint16_t exChk = fletcher16(secPtr, SECTOR_SIZE);
        uint8_t cb[2] = { exChk & 0xFF, exChk >> 8 };

        if (!write_all(ctx->fd, secPtr, SECTOR_SIZE) || !write_all(ctx->fd, cb, 2)) {
            if (!quiet) printf("  [ERR] Serial write error at sector %d/%d (LBA %u)\n", s + 1, count, lba + s);
            return false;
        }
        uint8_t rxCb[2];
        if (!read_exact(ctx->fd, rxCb, 2, 2500)) {
            if (!quiet) printf("  [ERR] Write checksum ACK timeout at sector %d/%d (LBA %u)\n", s + 1, count, lba + s);
            return false;
        }
        uint16_t rxChk = (uint16_t)rxCb[0] | ((uint16_t)rxCb[1] << 8);
        if (rxChk != exChk) {
            if (!quiet) printf("  [ERR] Server echoed bad checksum on sector %d/%d (got 0x%04X, expected 0x%04X)\n",
                               s + 1, count, rxChk, exChk);
            return false;
        }
        if (s + 1 < count) {
            uint8_t rem = (uint8_t)(count - 1 - s);
            if (!write_all(ctx->fd, &rem, 1)) return false;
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
    uint16_t roots = (uint16_t)sec[17] | ((uint16_t)sec[18] << 8);
    return (sec[0] == 0xEB || sec[0] == 0xE9) && (bps == 512) && (spc > 0) && (fats >= 1 && fats <= 2) && (roots >= 16);
}

// ============================================================================
// STAGE 1: BOOT EMULATION & BPB GEOMETRY DISCOVERY
// ============================================================================
static bool stage1_test_boot(DriveCtx *ctx, uint8_t simBootDl) {
    printf("=== [STAGE 1] Boot Emulation & Drive Inquiry ===\n");
    uint16_t packedPortBaud = 0x0CFE;
    uint8_t drvSel = ctx->unit ? 0xB0 : 0xA0;
    send_cmd(ctx->fd, CMD_INQUIRY, drvSel, 1, 0x01, packedPortBaud & 0xFF, packedPortBaud >> 8);

    uint8_t idSec[SECTOR_SIZE], idChk[2];
    if (!read_exact(ctx->fd, idSec, SECTOR_SIZE, 1500) || !read_exact(ctx->fd, idChk, 2, 500)) {
        printf("  [FAIL] No INQUIRY response from Unit %d\n", ctx->unit);
        return false;
    }
    if (((uint16_t)idChk[0] | ((uint16_t)idChk[1] << 8)) != fletcher16(idSec, SECTOR_SIZE)) {
        printf("  [FAIL] Identify Fletcher-16 mismatch\n");
        return false;
    }

    uint16_t *w = (uint16_t *)idSec;
    char model[41];
    decode_ata_string(idSec, 27, 20, model);
    ctx->cyls = w[1];
    ctx->heads = w[3];
    ctx->spt = w[6];
    uint8_t bFlagsHigh = (uint8_t)(w[158] << 1);
    ctx->isFloppy = (bFlagsHigh & 0x10) != 0;
    ctx->useLba = (!ctx->isFloppy) && ((w[49] & 0x0200) != 0);

    if (ctx->useLba) {
        ctx->totalSectors = (uint32_t)w[60] | ((uint32_t)w[61] << 16);
    } else {
        ctx->totalSectors = (uint32_t)ctx->cyls * ctx->heads * ctx->spt;
    }

    printf("  [OK] %s: '%s' | CHS=%u/%u/%u | Total=%u sectors (%.2f MB) | Mode=%s\n",
           ctx->isFloppy ? "FLOPPY" : "HDD", model, ctx->cyls, ctx->heads, ctx->spt,
           ctx->totalSectors, (ctx->totalSectors * 512.0) / (1024.0 * 1024.0),
           ctx->useLba ? "LBA28" : "CHS");

    uint8_t sec0[SECTOR_SIZE], vbr[SECTOR_SIZE];
    DriveCtx chsCtx = *ctx;
    chsCtx.useLba = false;
    if (!xub_read_sectors(&chsCtx, 0, 1, sec0, false)) return false;

    uint16_t sig0 = (uint16_t)sec0[510] | ((uint16_t)sec0[511] << 8);
    printf("  [OK] Sector 0 Signature: 0x%04X\n", sig0);

    if (ctx->isFloppy && sec0[0] == 0xFA && sec0[0x19] == 0xEA && !memcmp(&sec0[0x6A], "XTIDE FDD ERR", 13)) {
        uint8_t cl = sec0[0x2B], ch = sec0[0x2C];
        uint16_t targetCyl = (uint16_t)ch | (((uint16_t)(cl & 0xC0)) << 2);
        uint8_t targetSec = cl & 0x3F;
        uint32_t shadowLba = ((uint32_t)targetCyl * ctx->heads) * ctx->spt + (targetSec - 1);
        if (!xub_read_sectors(&chsCtx, shadowLba, 1, vbr, false)) return false;
        vbr[0x24] = simBootDl;
        ctx->vbrLba = 0;
        printf("  [OK] Chainloader Shadow VBR loaded from LBA %u (Patched DL=0x%02X)\n", shadowLba, simBootDl);
    } else if (ctx->isFloppy || is_valid_bpb(sec0)) {
        memcpy(vbr, sec0, SECTOR_SIZE);
        ctx->vbrLba = 0;
    } else {
        ctx->vbrLba = 0;
        for (int p = 0; p < 4; p++) {
            uint8_t *pe = sec0 + 0x1BE + p * 16;
            if (pe[4] != 0) {
                uint32_t startLba = (uint32_t)pe[8] | ((uint32_t)pe[9] << 8) | ((uint32_t)pe[10] << 16) | ((uint32_t)pe[11] << 24);
                if (ctx->vbrLba == 0 || pe[0] == 0x80) ctx->vbrLba = startLba;
            }
        }
        if (ctx->vbrLba == 0 || !xub_read_sectors(ctx, ctx->vbrLba, 1, vbr, false)) {
            printf("  [WARN] No valid FAT partition found; filesystem stages will be skipped.\n");
            return true;
        }
    }

    if (is_valid_bpb(vbr)) {
        ctx->hasFat     = true;
        ctx->secPerClus = vbr[13];
        ctx->rsvdSecs   = (uint16_t)vbr[14] | ((uint16_t)vbr[15] << 8);
        ctx->numFats    = vbr[16];
        ctx->rootEnts   = (uint16_t)vbr[17] | ((uint16_t)vbr[18] << 8);
        ctx->fatSecs    = (uint16_t)vbr[22] | ((uint16_t)vbr[23] << 8);
        uint32_t totSec = (uint16_t)vbr[19] | ((uint16_t)vbr[20] << 8);
        if (totSec == 0) {
            totSec = (uint32_t)vbr[32] | ((uint32_t)vbr[33] << 8) | ((uint32_t)vbr[34] << 16) | ((uint32_t)vbr[35] << 24);
        }

        ctx->fatLba   = ctx->vbrLba + ctx->rsvdSecs;
        ctx->rootLba  = ctx->fatLba + (uint32_t)ctx->numFats * ctx->fatSecs;
        ctx->rootSecs = ((uint32_t)ctx->rootEnts * 32 + 511) / 512;
        ctx->dataLba  = ctx->rootLba + ctx->rootSecs;
        uint32_t dataSecs = (totSec > (ctx->dataLba - ctx->vbrLba)) ? (totSec - (ctx->dataLba - ctx->vbrLba)) : 0;
        ctx->totalClusters = dataSecs / ctx->secPerClus;
        ctx->isFat16 = (ctx->totalClusters >= 4085);

        printf("  [OK] FAT%s BPB: Cluster=%u secs | FAT LBA=%u | Root LBA=%u (%u secs) | Data LBA=%u\n",
               ctx->isFat16 ? "16" : "12", ctx->secPerClus, ctx->fatLba, ctx->rootLba, ctx->rootSecs, ctx->dataLba);
    }
    return true;
}

// ============================================================================
// STAGES 2 & 3: SINGLE & MULTI-SECTOR READ / WRITE VERIFICATION
// ============================================================================
static bool stage2_3_sector_rw(const DriveCtx *ctx) {
    printf("\n=== [STAGE 2 & 3] Single & Multi-Sector Read/Write Verification ===\n");
    if (ctx->totalSectors < 32) {
        printf("  [SKIP] Drive too small for scratch sector tests.\n");
        return false;
    }

    // Use the last 16 sectors of the image and restore original content afterward
    uint32_t testLba = ctx->totalSectors - 16;
    uint8_t backup[16 * SECTOR_SIZE];
    uint8_t pattern[16 * SECTOR_SIZE];
    uint8_t verify[16 * SECTOR_SIZE];

    // Stage 2: Read single & multi-sector
    if (!xub_read_sectors(ctx, testLba, 1, backup, false)) return false;
    printf("  [PASS] Stage 2a: Single-sector read (LBA %u)\n", testLba);

    if (!xub_read_sectors(ctx, testLba, 16, backup, false)) return false;
    printf("  [PASS] Stage 2b: Multi-sector read (16 sectors / 8 KB @ LBA %u)\n", testLba);

    // Prepare deterministic pattern
    for (size_t i = 0; i < sizeof(pattern); i++) {
        pattern[i] = (uint8_t)((i * 73 + 0x5A) ^ (i >> 8));
    }

    // Stage 3a: Single-sector write & verify
    if (!xub_write_sectors(ctx, testLba, 1, pattern, false)) return false;
    memset(verify, 0, SECTOR_SIZE);
    if (!xub_read_sectors(ctx, testLba, 1, verify, false)) return false;
    if (memcmp(pattern, verify, SECTOR_SIZE) != 0) {
        printf("  [FAIL] Stage 3a: Single-sector verify data mismatch!\n");
        xub_write_sectors(ctx, testLba, 16, backup, true);
        return false;
    }
    printf("  [PASS] Stage 3a: Single-sector write + verify (LBA %u)\n", testLba);

    // Stage 3b: Multi-sector write (16 sectors) & verify
    if (!xub_write_sectors(ctx, testLba, 16, pattern, false)) {
        xub_write_sectors(ctx, testLba, 16, backup, true);
        return false;
    }
    memset(verify, 0, sizeof(verify));
    if (!xub_read_sectors(ctx, testLba, 16, verify, false)) {
        xub_write_sectors(ctx, testLba, 16, backup, true);
        return false;
    }
    if (memcmp(pattern, verify, sizeof(pattern)) != 0) {
        printf("  [FAIL] Stage 3b: Multi-sector (16x) verify data mismatch!\n");
        xub_write_sectors(ctx, testLba, 16, backup, true);
        return false;
    }
    printf("  [PASS] Stage 3b: Multi-sector write + verify (16 sectors / 8 KB)\n");

    // Restore original disk sectors
    if (!xub_write_sectors(ctx, testLba, 16, backup, false)) {
        printf("  [WARN] Failed to restore backup sectors at LBA %u\n", testLba);
        return false;
    }
    return true;
}

// ============================================================================
// STAGES 4 & 5: RAW SECTOR READ & WRITE BENCHMARKS
// ============================================================================
static bool stage4_5_sector_benchmarks(const DriveCtx *ctx) {
    printf("\n=== [STAGE 4 & 5] Raw Sector Read & Write Benchmarks ===\n");
    const uint8_t burstSecs = 16; // 8 KB per INT 13h burst
    const int iterations = 8;     // 64 KB total transferred
    uint32_t benchLba = ctx->totalSectors - burstSecs;

    uint8_t backup[16 * SECTOR_SIZE];
    uint8_t buf[16 * SECTOR_SIZE];
    if (!xub_read_sectors(ctx, benchLba, burstSecs, backup, false)) return false;
    memcpy(buf, backup, sizeof(buf));

    // Stage 4: Read benchmark
    double t0 = now_sec();
    for (int i = 0; i < iterations; i++) {
        if (!xub_read_sectors(ctx, benchLba, burstSecs, buf, false)) return false;
    }
    double dtRead = now_sec() - t0;
    double totalKb = (double)(burstSecs * iterations * SECTOR_SIZE) / 1024.0;
    printf("  [BENCH] Stage 4 Raw Read  (%d x %u secs = %.0f KB): %.2f s -> %.2f KB/s (%.1f sec/s)\n",
           iterations, burstSecs, totalKb, dtRead, totalKb / dtRead, (burstSecs * iterations) / dtRead);

    // Stage 5: Write benchmark
    t0 = now_sec();
    for (int i = 0; i < iterations; i++) {
        if (!xub_write_sectors(ctx, benchLba, burstSecs, buf, false)) {
            xub_write_sectors(ctx, benchLba, burstSecs, backup, true);
            return false;
        }
    }
    double dtWrite = now_sec() - t0;
    printf("  [BENCH] Stage 5 Raw Write (%d x %u secs = %.0f KB): %.2f s -> %.2f KB/s (%.1f sec/s)\n",
           iterations, burstSecs, totalKb, dtWrite, totalKb / dtWrite, (burstSecs * iterations) / dtWrite);

    xub_write_sectors(ctx, benchLba, burstSecs, backup, true);
    return true;
}

// ============================================================================
// FAT12 / FAT16 HELPERS FOR STAGES 6–9
// ============================================================================
static uint16_t fat_get_entry(const uint8_t *fat, bool isFat16, uint16_t clus) {
    if (isFat16) {
        return (uint16_t)fat[clus * 2] | ((uint16_t)fat[clus * 2 + 1] << 8);
    } else {
        uint32_t off = clus + (clus / 2);
        uint16_t val = (uint16_t)fat[off] | ((uint16_t)fat[off + 1] << 8);
        return (clus & 1) ? (val >> 4) : (val & 0x0FFF);
    }
}

static void fat_set_entry(uint8_t *fat, bool isFat16, uint16_t clus, uint16_t val) {
    if (isFat16) {
        fat[clus * 2]     = val & 0xFF;
        fat[clus * 2 + 1] = val >> 8;
    } else {
        uint32_t off = clus + (clus / 2);
        uint16_t cur = (uint16_t)fat[off] | ((uint16_t)fat[off + 1] << 8);
        if (clus & 1) {
            cur = (cur & 0x000F) | ((val & 0x0FFF) << 4);
        } else {
            cur = (cur & 0xF000) | (val & 0x0FFF);
        }
        fat[off]     = cur & 0xFF;
        fat[off + 1] = cur >> 8;
    }
}

static uint16_t fat_find_free_cluster(const uint8_t *fat, bool isFat16, uint32_t maxClus, uint16_t startHint) {
    for (uint32_t c = startHint; c < maxClus + 2; c++) {
        if (fat_get_entry(fat, isFat16, (uint16_t)c) == 0) return (uint16_t)c;
    }
    return 0;
}

// ============================================================================
// HELPER: WRITE ONLY MODIFIED (DIRTY) FAT SECTORS TO FAT1 & FAT2
// ============================================================================
static uint32_t fat_commit_dirty(const DriveCtx *ctx, const uint8_t *oldFat, const uint8_t *newFat) {
    uint32_t dirtySecs = 0;
    for (uint32_t s = 0; s < ctx->fatSecs; ) {
        if (memcmp(oldFat + s * SECTOR_SIZE, newFat + s * SECTOR_SIZE, SECTOR_SIZE) == 0) {
            s++;
            continue;
        }
        // Coalesce contiguous dirty FAT sectors into a single multi-sector write
        uint8_t run = 1;
        while ((s + run) < ctx->fatSecs && run < 32 &&
               memcmp(oldFat + (s + run) * SECTOR_SIZE, newFat + (s + run) * SECTOR_SIZE, SECTOR_SIZE) != 0) {
            run++;
        }
        for (uint32_t f = 0; f < ctx->numFats; f++) {
            uint32_t fLba = ctx->fatLba + f * ctx->fatSecs + s;
            xub_write_sectors(ctx, fLba, run, newFat + s * SECTOR_SIZE, true);
        }
        dirtySecs += run;
        s += run;
    }
    return dirtySecs;
}

// ============================================================================
// STAGES 6, 7, 8 & 9: FOLDER/FILE LISTING, CREATION & BENCHMARKS
// ============================================================================
static bool stage6_to_9_filesystem(const DriveCtx *ctx) {
    printf("\n=== [STAGE 6 - 9] FAT Directory Listing, File/Folder Write & File Benchmarks ===\n");
    if (!ctx->hasFat || ctx->rootSecs == 0 || ctx->fatSecs == 0) {
        printf("  [SKIP] No valid FAT12/FAT16 filesystem detected on drive.\n");
        return false;
    }

    uint8_t *rootBuf    = malloc(ctx->rootSecs * SECTOR_SIZE);
    uint8_t *fatBuf     = malloc(ctx->fatSecs * SECTOR_SIZE);
    uint8_t *origFatBuf = malloc(ctx->fatSecs * SECTOR_SIZE);
    if (!rootBuf || !fatBuf || !origFatBuf) {
        free(rootBuf); free(fatBuf); free(origFatBuf);
        return false;
    }

    // Read full Root Directory
    for (uint32_t off = 0; off < ctx->rootSecs; ) {
        uint8_t chunk = (ctx->rootSecs - off > 32) ? 32 : (uint8_t)(ctx->rootSecs - off);
        if (!xub_read_sectors(ctx, ctx->rootLba + off, chunk, rootBuf + off * SECTOR_SIZE, false)) {
            free(rootBuf); free(fatBuf); free(origFatBuf);
            return false;
        }
        off += chunk;
    }

    // Stage 6: List all folders and files in Root Directory
    printf("  [STAGE 6] Root Directory Listing:\n");
    int freeSlot = -1;
    int totalRootEnts = ctx->rootSecs * 16;
    for (int i = 0; i < totalRootEnts; i++) {
        uint8_t *de = rootBuf + i * 32;
        if (de[0] == 0x00 || de[0] == 0xE5) {
            if (freeSlot < 0) freeSlot = i;
            if (de[0] == 0x00) break;
            continue;
        }
        if ((de[11] & 0x08) || (de[11] == 0x0F)) continue;

        bool isDir = (de[11] & 0x10) != 0;
        char name[13];
        snprintf(name, sizeof(name), "%.8s.%.3s", de, de + 8);
        uint32_t fsize = (uint32_t)de[28] | ((uint32_t)de[29] << 8) | ((uint32_t)de[30] << 16) | ((uint32_t)de[31] << 24);
        uint16_t clus  = (uint16_t)de[26] | ((uint16_t)de[27] << 8);
        printf("    %-5s %-12s  %9u bytes  (cluster %u)\n",
               isDir ? "[DIR]" : "[FILE]", name, fsize, clus);
    }

    if (freeSlot < 0) {
        printf("  [WARN] Root directory full; skipping Stages 7-9.\n");
        free(rootBuf); free(fatBuf); free(origFatBuf);
        return true;
    }

    // Read FAT1 and save clean snapshot for dirty-sector diffing
    for (uint32_t off = 0; off < ctx->fatSecs; ) {
        uint8_t chunk = (ctx->fatSecs - off > 32) ? 32 : (uint8_t)(ctx->fatSecs - off);
        if (!xub_read_sectors(ctx, ctx->fatLba + off, chunk, fatBuf + off * SECTOR_SIZE, false)) {
            free(rootBuf); free(fatBuf); free(origFatBuf);
            return false;
        }
        off += chunk;
    }
    memcpy(origFatBuf, fatBuf, ctx->fatSecs * SECTOR_SIZE);

    // Stage 7: Create folder 'XUBTEST' and write 16 KB file 'BENCH.BIN' inside it
    const uint32_t testFileBytes = 16384; // 16 KB (32 sectors)
    uint32_t clusBytes = (uint32_t)ctx->secPerClus * SECTOR_SIZE;
    uint32_t neededFileClus = (testFileBytes + clusBytes - 1) / clusBytes;
    uint16_t eoc = ctx->isFat16 ? 0xFFFF : 0x0FFF;

    uint16_t dirClus = fat_find_free_cluster(fatBuf, ctx->isFat16, ctx->totalClusters, 2);
    if (dirClus == 0) {
        printf("  [FAIL] Stage 7: Disk full, no free cluster for test folder.\n");
        free(rootBuf); free(fatBuf); free(origFatBuf);
        return false;
    }
    fat_set_entry(fatBuf, ctx->isFat16, dirClus, eoc);

    uint16_t *fileChain = calloc(neededFileClus, sizeof(uint16_t));
    uint16_t searchHint = dirClus + 1;
    for (uint32_t c = 0; c < neededFileClus; c++) {
        uint16_t fc = fat_find_free_cluster(fatBuf, ctx->isFat16, ctx->totalClusters, searchHint);
        if (fc == 0) {
            printf("  [FAIL] Stage 7: Not enough free clusters for %u-byte test file.\n", testFileBytes);
            free(fileChain); free(rootBuf); free(fatBuf); free(origFatBuf);
            return false;
        }
        fileChain[c] = fc;
        fat_set_entry(fatBuf, ctx->isFat16, fc, eoc);
        searchHint = fc + 1;
    }
    for (uint32_t c = 0; c + 1 < neededFileClus; c++) {
        fat_set_entry(fatBuf, ctx->isFat16, fileChain[c], fileChain[c + 1]);
    }

    // Prepare directory cluster for 'XUBTEST' containing '.', '..', and 'BENCH.BIN'
    uint8_t *dirClusterBuf = calloc(ctx->secPerClus, SECTOR_SIZE);
    memcpy(dirClusterBuf + 0, ".          ", 11);
    dirClusterBuf[11] = 0x10;
    dirClusterBuf[26] = dirClus & 0xFF; dirClusterBuf[27] = dirClus >> 8;

    memcpy(dirClusterBuf + 32, "..         ", 11);
    dirClusterBuf[32 + 11] = 0x10;

    uint8_t *fEnt = dirClusterBuf + 64;
    memcpy(fEnt, "BENCH   BIN", 11);
    fEnt[11] = 0x20;
    fEnt[26] = fileChain[0] & 0xFF; fEnt[27] = fileChain[0] >> 8;
    fEnt[28] = testFileBytes & 0xFF;
    fEnt[29] = (testFileBytes >> 8) & 0xFF;
    fEnt[30] = (testFileBytes >> 16) & 0xFF;
    fEnt[31] = (testFileBytes >> 24) & 0xFF;

    // Add 'XUBTEST' entry to Root Directory
    uint8_t *rEnt = rootBuf + freeSlot * 32;
    uint8_t savedRootEnt[32];
    memcpy(savedRootEnt, rEnt, 32);
    memset(rEnt, 0, 32);
    memcpy(rEnt, "XUBTEST    ", 11);
    rEnt[11] = 0x10;
    rEnt[26] = dirClus & 0xFF; rEnt[27] = dirClus >> 8;

    uint32_t dirLba = ctx->dataLba + (uint32_t)(dirClus - 2) * ctx->secPerClus;
    uint32_t rootSecIdx = (uint32_t)(freeSlot * 32) / SECTOR_SIZE;
    if (!xub_write_sectors(ctx, dirLba, ctx->secPerClus, dirClusterBuf, false) ||
        !xub_write_sectors(ctx, ctx->rootLba + rootSecIdx, 1, rootBuf + rootSecIdx * SECTOR_SIZE, false)) {
        printf("  [FAIL] Stage 7: Failed writing directory metadata.\n");
        free(dirClusterBuf); free(fileChain); free(rootBuf); free(fatBuf); free(origFatBuf);
        return false;
    }

    // Stage 9: Benchmark file write (data clusters + only dirty FAT sectors)
    uint8_t *fileData = malloc(neededFileClus * clusBytes);
    uint8_t *readBack = malloc(neededFileClus * clusBytes);
    for (uint32_t i = 0; i < testFileBytes; i++) fileData[i] = (uint8_t)((i * 31) ^ 0xA5);

    double t0 = now_sec();
    for (uint32_t c = 0; c < neededFileClus; ) {
        // Coalesce contiguous file clusters into single multi-sector writes (just like DOS)
        uint8_t runClus = 1;
        while ((c + runClus) < neededFileClus &&
               fileChain[c + runClus] == fileChain[c + runClus - 1] + 1 &&
               (uint32_t)(runClus + 1) * ctx->secPerClus <= 32) {
            runClus++;
        }
        uint32_t cLba = ctx->dataLba + (uint32_t)(fileChain[c] - 2) * ctx->secPerClus;
        uint8_t secsToWrite = runClus * ctx->secPerClus;
        if (!xub_write_sectors(ctx, cLba, secsToWrite, fileData + c * clusBytes, false)) {
            printf("  [FAIL] Stage 7/9: File cluster write failed.\n");
            free(readBack); free(fileData); free(dirClusterBuf); free(fileChain); free(rootBuf); free(fatBuf); free(origFatBuf);
            return false;
        }
        c += runClus;
    }
    uint32_t dirtyFatSecs = fat_commit_dirty(ctx, origFatBuf, fatBuf);
    double dtFileWrite = now_sec() - t0;

    printf("  [PASS] Stage 7: Created folder '\\XUBTEST' and file '\\XUBTEST\\BENCH.BIN' (%u bytes)\n", testFileBytes);
    printf("  [BENCH] Stage 9 File Write (incl. %u dirty FAT secs x %u FATs, %.1f KB): %.2f s -> %.2f KB/s\n",
           dirtyFatSecs, ctx->numFats, testFileBytes / 1024.0, dtFileWrite, (testFileBytes / 1024.0) / dtFileWrite);

    // Stage 8: Benchmark file read by traversing FAT cluster chain
    t0 = now_sec();
    uint16_t curClus = fileChain[0];
    uint32_t clusRead = 0;
    while (curClus >= 2 && curClus < (ctx->isFat16 ? 0xFFF8 : 0x0FF8) && clusRead < neededFileClus) {
        uint32_t cLba = ctx->dataLba + (uint32_t)(curClus - 2) * ctx->secPerClus;
        if (!xub_read_sectors(ctx, cLba, ctx->secPerClus, readBack + clusRead * clusBytes, false)) {
            printf("  [FAIL] Stage 8: File read failed at cluster %u.\n", curClus);
            break;
        }
        clusRead++;
        curClus = fat_get_entry(fatBuf, ctx->isFat16, curClus);
    }
    double dtFileRead = now_sec() - t0;

    if (memcmp(fileData, readBack, testFileBytes) == 0) {
        printf("  [PASS] Stage 8: Verified '\\XUBTEST\\BENCH.BIN' contents byte-for-byte!\n");
        printf("  [BENCH] Stage 8 File Read  (FAT cluster traversal, %.1f KB): %.2f s -> %.2f KB/s\n",
               testFileBytes / 1024.0, dtFileRead, (testFileBytes / 1024.0) / dtFileRead);
    } else {
        printf("  [FAIL] Stage 8: File data verification mismatch!\n");
    }

    // Cleanup: Restore original Root Directory entry and commit only dirty FAT sectors
    memcpy(rEnt, savedRootEnt, 32);
    xub_write_sectors(ctx, ctx->rootLba + rootSecIdx, 1, rootBuf + rootSecIdx * SECTOR_SIZE, true);
    fat_commit_dirty(ctx, fatBuf, origFatBuf);
    printf("  [OK] Cleaned up '\\XUBTEST\\BENCH.BIN' and restored dirty FAT sectors.\n");

    free(readBack);
    free(fileData);
    free(dirClusterBuf);
    free(fileChain);
    free(rootBuf);
    free(fatBuf);
    free(origFatBuf);
    return true;
}

int main(int argc, char **argv) {
    const char *port = "/dev/ttyS0";
    int baud = 115200;
    int unit = 0;
    uint8_t simBootDl = 0x00;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) port = argv[++i];
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) baud = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-u") && i + 1 < argc) unit = atoi(argv[++i]) & 1;
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) simBootDl = (uint8_t)strtol(argv[++i], NULL, 0);
        else if (argv[i][0] == '/') port = argv[i];
    }

    printf("====================================================================\n");
    printf(" XTIDE Universal BIOS (XUB) Comprehensive 9-Stage Test & Benchmark\n");
    printf(" Port: %s @ %d baud | Unit: %d (%s) | Boot DL=0x%02X\n",
           port, baud, unit, unit ? "Slave" : "Master", simBootDl);
    printf("====================================================================\n\n");

    DriveCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.unit = unit;
    ctx.fd = open_port(port, baud);
    if (ctx.fd < 0) return 1;

    if (!stage1_test_boot(&ctx, simBootDl)) { close(ctx.fd); return 1; }
    if (!stage2_3_sector_rw(&ctx))          { close(ctx.fd); return 1; }
    if (!stage4_5_sector_benchmarks(&ctx))  { close(ctx.fd); return 1; }
    if (!stage6_to_9_filesystem(&ctx))      { close(ctx.fd); return 1; }

    printf("\n====================================================================\n");
    printf(" ALL 9 TEST & BENCHMARK STAGES COMPLETED!\n");
    printf("====================================================================\n");

    close(ctx.fd);
    return 0;
}
