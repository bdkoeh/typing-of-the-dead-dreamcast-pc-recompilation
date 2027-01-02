/**
 * Dreamcast BIOS syscall emulation. See dc_bios.h.
 *
 * Deliberately minimal: each syscall returns what a healthy machine with
 * default settings would, and anything unrecognised is logged and failed
 * rather than silently returning success. A game that gets a plausible answer
 * carries on; one that gets silence stalls, which is the failure we are here
 * to remove.
 */

#include "hal/dc_bios.h"
#include "hal/dc_hardware.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 128KB, the size of a Dreamcast's flash. Erased flash reads as 0xFF; starting
 * from zeros makes a game think there is a corrupt block rather than a blank
 * one. Writes land here so a game can read back what it just wrote - a settings
 * partition gets formatted and re-read during boot, and dropping the write
 * turns that into an endless reformat loop. */
#define FLASH_SIZE 0x20000
static uint8_t g_flash_store[FLASH_SIZE];
static int g_flash_ready = 0;

static void flash_init(void) {
    if (g_flash_ready)
        return;
    memset(g_flash_store, 0xFF, sizeof g_flash_store);
    g_flash_ready = 1;
}

/* Flashrom partition layout, as the BIOS reports it. Offsets and sizes are
 * fixed across retail units. */
static const struct { uint32_t offset, size; } FLASH_PARTS[] = {
    { 0x00000, 0x08000 },   /* 0: factory settings */
    { 0x08000, 0x08000 },   /* 1: reserved */
    { 0x10000, 0x04000 },   /* 2: block 1 user settings */
    { 0x14000, 0x04000 },   /* 3: block 1 game settings */
    { 0x18000, 0x04000 },   /* 4: block 2 user settings */
    { 0x1C000, 0x04000 },   /* 5: block 2 game settings */
};
#define FLASH_PART_COUNT ((int)(sizeof FLASH_PARTS / sizeof FLASH_PARTS[0]))

void sh4_bios_set_flashrom(const void *data, uint32_t size) {
    flash_init();
    if (data && size)
        memcpy(g_flash_store, data, size < FLASH_SIZE ? size : FLASH_SIZE);
}

void sh4_bios_install_vectors(SH4CPU *cpu) {
    /* Each vector holds its own address, so a call through the table lands
     * somewhere sh4_bios_syscall() can identify. */
    for (uint32_t v = BIOS_VEC_FIRST; v <= BIOS_VEC_LAST; v += 4)
        sh4_write32(cpu, v, v);
    printf("[BIOS] syscall vectors installed (0x%08X-0x%08X)\n",
           BIOS_VEC_FIRST, BIOS_VEC_LAST);
}

static int syscall_flashrom(SH4CPU *cpu) {
    uint32_t sel = cpu->r[7];
    switch (sel) {
    case 0: {   /* info(part, &offset, &size) -> 0 ok, -1 bad part */
        int part = (int)cpu->r[4];
        if (part < 0 || part >= FLASH_PART_COUNT)
            return -1;
        sh4_write32(cpu, cpu->r[5], FLASH_PARTS[part].offset);
        sh4_write32(cpu, cpu->r[5] + 4, FLASH_PARTS[part].size);
        return 0;
    }
    case 1: {   /* read(offset, dest, count) -> bytes read, or -1 */
        flash_init();
        uint32_t off = cpu->r[4], dest = cpu->r[5], count = cpu->r[6];
        for (uint32_t i = 0; i < count; i++) {
            uint8_t b = (off + i < FLASH_SIZE) ? g_flash_store[off + i] : 0xFF;
            sh4_write8(cpu, dest + i, b);
        }
        return (int)count;
    }
    case 2: {   /* write(offset, src, count) -> bytes written */
        flash_init();
        uint32_t off = cpu->r[4], src = cpu->r[5], count = cpu->r[6];
        for (uint32_t i = 0; i < count; i++) {
            if (off + i < FLASH_SIZE)
                g_flash_store[off + i] = sh4_read8(cpu, src + i);
        }
        return (int)count;
    }
    case 3: {   /* delete(offset): erase the partition containing it */
        flash_init();
        uint32_t off = cpu->r[4];
        for (int i = 0; i < FLASH_PART_COUNT; i++) {
            if (off >= FLASH_PARTS[i].offset &&
                off < FLASH_PARTS[i].offset + FLASH_PARTS[i].size) {
                memset(g_flash_store + FLASH_PARTS[i].offset, 0xFF,
                       FLASH_PARTS[i].size);
                break;
            }
        }
        return 0;
    }
    default:
        printf("[BIOS] flashrom: unknown selector %u\n", sel);
        return -1;
    }
}

static int syscall_sysinfo(SH4CPU *cpu) {
    switch (cpu->r[7]) {
    case 0:     /* init - copies the unit ID out of flash */
        return 0;
    case 2:     /* id() -> pointer to the 8-byte unit ID */
        return (int)0x8C000068u;
    case 3:     /* icon() */
        return 0;
    default:
        printf("[BIOS] sysinfo: unknown selector %u\n", cpu->r[7]);
        return -1;
    }
}

/* The BIOS ROM font is Sega's and is not shipped. A host can supply a font of
 * its own in the same layout (12x24 glyphs, 36 bytes each, index = character
 * - 32): it returns the guest address it put it at. */
uint32_t (*dcrecomp_romfont_hook)(SH4CPU *cpu);

static int syscall_romfont(SH4CPU *cpu) {
    switch (cpu->r[1]) {
    case 0:     /* address of the ROM font */
        { static int said; if (!said) { said = 1; printf("[BIOS] romfont address requested%s\n", dcrecomp_romfont_hook ? "" : " (no font: text drawn with it stays blank)"); } }
        return dcrecomp_romfont_hook ? (int)dcrecomp_romfont_hook(cpu) : 0;
    case 1:     /* lock */
        return 0;
    case 2:     /* unlock */
        return 0;
    default:
        return 0;
    }
}

/* ---- GD-ROM (GDC) ------------------------------------------------------
 *
 * Games reach the drive through vector 0x8C0000BC, with r7 selecting a call:
 *
 *   0 ReqCmd(cmd, param)     queue a command, returns a request id
 *   1 GetCmdStat(id, stat)   0 = done, 1 = still processing
 *   2 ExecServer()           let the drive make progress
 *   3 InitSystem()           reset the driver
 *   4 GetDrvStat(stat)       stat[0] = drive state, stat[1] = disc type
 *
 * We complete commands synchronously inside ReqCmd - there is no drive to wait
 * for - and report "done" from the first GetCmdStat. Sector reads are served
 * from the disc's data track, which is what the game actually wants: its files
 * live at absolute LBAs on the disc, not in the extracted directory.
 */

#define GDC_CMD_PIOREAD   16
#define GDC_CMD_DMAREAD   17
#define GDC_CMD_GETTOC    18
#define GDC_CMD_GETTOC2   19
#define GDC_CMD_INIT      24
#define GDC_CMD_GETSES    35

#define GDC_SECTOR_SIZE   2048
#define GDC_RAW_SECTOR    2352
#define GDC_DATA_OFFSET   16      /* MODE1: sync + header before user data */

/* Sectors served since we last charged for them. A drive reads about 900 a
 * second. */
static unsigned gdc_sectors_read = 0;
#define GDC_SECTORS_PER_SECOND 900

#define GDC_MAX_TRACKS 24

static struct {
    FILE *f;
    uint32_t start_lba;
    uint32_t sectors;
} g_tracks[GDC_MAX_TRACKS];
static int g_track_count = 0;
static uint32_t g_disc_start_lba = 0;   /* first data track, for the TOC */
static uint32_t g_gdc_next_id = 1;
static uint32_t g_gdc_last_id = 0;
static uint32_t g_gdc_reported_id = 0xFFFFFFFFu;
static int g_gdc_served = 0;
static uint32_t g_gdc_active_id = 0;     /* command not yet reported complete */
static int g_gdc_active_age = 0;
static uint32_t g_gdc_head_fad = 45150;  /* where the pickup is after the last read */
static uint32_t g_gdc_last_bytes = 0;   /* bytes the last read command transferred */

void sh4_bios_set_gdrom_track(const char *path, uint32_t start_lba) {
    if (g_track_count >= GDC_MAX_TRACKS) {
        printf("[BIOS] gdrom: too many tracks, ignoring %s\n", path);
        return;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("[BIOS] gdrom: cannot open %s\n", path);
        return;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    g_tracks[g_track_count].f = f;
    g_tracks[g_track_count].start_lba = start_lba;
    g_tracks[g_track_count].sectors = (uint32_t)(size / GDC_RAW_SECTOR);
    if (g_track_count == 0)
        g_disc_start_lba = start_lba;
    printf("[BIOS] gdrom: track %d = %s, LBA %u..%u\n",
           g_track_count, path, start_lba,
           start_lba + g_tracks[g_track_count].sectors - 1);
    g_track_count++;
}

/* A front end can supply the contents of a sector itself (return NULL to
 * read the disc), e.g. to replace one file of the disc with its own. */
const uint8_t *(*dcrecomp_gd_sector_hook)(uint32_t lba);
/* Read one 2048-byte sector of the disc image as it is, no hook. 0 = ok. */
int dcrecomp_gd_read_raw(uint32_t lba, uint8_t *out) {
    uint8_t raw[GDC_RAW_SECTOR];
    for (int t = 0; t < g_track_count; t++) {
        if (lba < g_tracks[t].start_lba || lba >= g_tracks[t].start_lba + g_tracks[t].sectors) continue;
        if (fseek(g_tracks[t].f, (long)(lba - g_tracks[t].start_lba) * GDC_RAW_SECTOR, SEEK_SET)) return -1;
        if (fread(raw, 1, GDC_RAW_SECTOR, g_tracks[t].f) != GDC_RAW_SECTOR) return -1;
        memcpy(out, raw + GDC_DATA_OFFSET, GDC_SECTOR_SIZE);
        return 0;
    }
    return -1;
}

/* Copy `count` 2048-byte sectors starting at absolute `lba` into guest memory. */
static int gdc_read_sectors(SH4CPU *cpu, uint32_t lba, uint32_t count, uint32_t dest) {
    static uint8_t sector[GDC_RAW_SECTOR];
    for (uint32_t i = 0; i < count; i++) {
        memset(sector, 0, sizeof sector);
        gdc_sectors_read++;
        uint32_t want = lba + i;
        for (int t = 0; t < g_track_count; t++) {
            if (want < g_tracks[t].start_lba ||
                want >= g_tracks[t].start_lba + g_tracks[t].sectors)
                continue;
            long off = (long)(want - g_tracks[t].start_lba) * GDC_RAW_SECTOR;
            if (fseek(g_tracks[t].f, off, SEEK_SET) == 0)
                fread(sector, 1, GDC_RAW_SECTOR, g_tracks[t].f);
            break;
        }
        const uint8_t *user = sector + GDC_DATA_OFFSET;
        if (dcrecomp_gd_sector_hook) { const uint8_t *h = dcrecomp_gd_sector_hook(want); if (h) user = h; }
        uint32_t at = dest + i * GDC_SECTOR_SIZE;

        /* Straight into RAM when the destination is RAM, which it always is for
         * a disc transfer. Going through sh4_write8 a byte at a time made a
         * game that streams assets - this one issues 20k reads a minute -
         * spend all its time in the copy. */
        uint8_t *ram = sh4_get_ram_ptr();
        uint32_t phys = at & 0x1FFFFFFF;
        if (ram && phys >= DC_RAM_BASE &&
            phys + GDC_SECTOR_SIZE <= DC_RAM_BASE + sh4_get_ram_size()) {
            memcpy(ram + (phys & sh4_get_ram_mask()), user, GDC_SECTOR_SIZE);
        } else {
            for (uint32_t b = 0; b < GDC_SECTOR_SIZE; b++)
                sh4_write8(cpu, at + b, user[b]);
        }
    }
    return 0;
}

/* Optional observer for sector reads (debugging aid for game ports). */
void (*dcrecomp_gdrom_read_hook)(uint32_t fad, uint32_t count, uint32_t dest) = NULL;

static int gdc_exec(SH4CPU *cpu, uint32_t cmd, uint32_t param) {
    static int logged = 0;
    switch (cmd) {
    case GDC_CMD_PIOREAD:
    case GDC_CMD_DMAREAD: {
        /* param -> { lba, count, buffer, ... } */
        uint32_t lba   = sh4_read32(cpu, param);
        uint32_t count = sh4_read32(cpu, param + 4);
        uint32_t dest  = sh4_read32(cpu, param + 8);
        { static unsigned long n = 0, sectors = 0;
          n++; sectors += count;
          if ((n % 200) == 0)
              printf("[BIOS] gdrom: %lu reads, %lu sectors (%lu KB)\n", n, sectors, sectors * 2); }
        if (logged < 4000) {
            logged++;
            printf("[BIOS] gdrom read: lba %u x%u -> 0x%08X (p3=0x%08X)\n", lba, count, dest, sh4_read32(cpu, param + 12));
        }
        if (dcrecomp_gdrom_read_hook) dcrecomp_gdrom_read_hook(lba, count, dest);
        int r = gdc_read_sectors(cpu, lba, count, dest);
        g_gdc_last_bytes = count * GDC_SECTOR_SIZE;
        g_gdc_head_fad = lba + count;
        if (gdc_sectors_read) {
            sh4_credit_elapsed_ms(gdc_sectors_read * 1000u / GDC_SECTORS_PER_SECOND);
            gdc_sectors_read = 0;
        }
        return r;
    }
    case GDC_CMD_INIT:
        return 0;
    case 34: {  /* GETSCD(format, size, dest): sub-channel data. Streaming
                 * file code polls format 1 (Q channel) for the head position. */
        uint32_t fmt  = sh4_read32(cpu, param) & 0xF;
        uint32_t size = sh4_read32(cpu, param + 4);
        uint32_t dst  = sh4_read32(cpu, param + 8);
        uint8_t scd[100];
        memset(scd, 0, sizeof scd);
        scd[1] = 0x15;                      /* audio status: none */
        if (fmt == 0) {
            scd[3] = 100;
        } else {
            uint32_t fad = g_gdc_head_fad, track = 1, start = 150;
            for (int t = 0; t < g_track_count; t++)
                if (fad >= g_tracks[t].start_lba) { track = (uint32_t)t + 1; start = g_tracks[t].start_lba; }
            if (fad >= 45150 && track < 3) track = 3;
            uint32_t rel = fad - start;
            scd[3] = 0x0E;
            scd[4] = 0x41;                  /* data track, ADR 1 */
            scd[5] = (uint8_t)track;
            scd[6] = 1;
            scd[7] = (uint8_t)(rel >> 16); scd[8] = (uint8_t)(rel >> 8); scd[9] = (uint8_t)rel;
            scd[11] = (uint8_t)(fad >> 16); scd[12] = (uint8_t)(fad >> 8); scd[13] = (uint8_t)fad;
        }
        if (size > sizeof scd) size = sizeof scd;
        if (dst)
            for (uint32_t i = 0; i < size; i++) sh4_write8(cpu, dst + i, scd[i]);
        g_gdc_last_bytes = size;
        return 0;
    }
    case 40: {  /* GET_VER: 28-byte version string into the caller's buffer */
        static const char ver[28] = "GDC Version 1.10 1999-03-31";
        uint32_t dst = param ? sh4_read32(cpu, param) : 0;   /* params[0] */
        if (dst)
            for (int i = 0; i < 28; i++)
                sh4_write8(cpu, dst + i, (uint8_t)ver[i]);
        return 0;
    }
    case 30:    /* REQ_MODE: speed, standby, read flags, read retry */
        if (param && sh4_read32(cpu, param)) {
            uint32_t dst = sh4_read32(cpu, param);
            sh4_write32(cpu, dst + 0, 0);
            sh4_write32(cpu, dst + 4, 0x00B4);
            sh4_write32(cpu, dst + 8, 0x19);
            sh4_write32(cpu, dst + 12, 0x08);
        }
        return 0;
    case 31:    /* SET_MODE */
    case 27:    /* SEEK */
    case 22:    /* PAUSE */
    case 33:    /* STOP */
        return 0;
    case GDC_CMD_GETTOC:
    case GDC_CMD_GETTOC2:
        /* A TOC the game can parse: one data track starting where ours does. */
        if (param) {
            uint32_t out = sh4_read32(cpu, param + 4);
            if (out) {
                for (int i = 0; i < 99; i++)
                    sh4_write32(cpu, out + i * 4, 0xFFFFFFFFu);
                sh4_write32(cpu, out + 0, 0x41000000u | g_disc_start_lba);
                sh4_write32(cpu, out + 99 * 4, 0x41000000u | g_disc_start_lba);
            }
        }
        return 0;
    default:
        if (logged < 8) {
            logged++;
            printf("[BIOS] gdrom: unhandled command %u (param 0x%08X)\n", cmd, param);
        }
        return 0;
    }
}

static int syscall_gdrom(SH4CPU *cpu) {
    { static int n = 0, cap = -1; if (cap < 0) cap = getenv("DCRECOMP_GDLOG") ? 100000 : 60;
      if (n < cap && cpu->r[7] != 2 && cpu->r[7] != 5) { n++; printf("[BIOS] gdrom call r7=%u r6=%d r4=0x%08X r5=0x%08X pr=0x%08X\n", cpu->r[7], (int)cpu->r[6], cpu->r[4], cpu->r[5], cpu->pr); } }
    switch (cpu->r[7]) {
    case 0: {   /* ReqCmd(cmd, param) -> request id, 0 on refusal */
        static int reqlog = 0;
        if (reqlog < 8) {
            reqlog++;
            printf("[BIOS] gdrom ReqCmd cmd=%u param=0x%08X\n", cpu->r[4], cpu->r[5]);
        }
        /* One command at a time: until the driver has collected the result
         * of the last one, a new request is refused. Sega's file system
         * relies on it - its drive-status poll overwrites the "current
         * request" slot unless the BIOS says no. */
        if (g_gdc_active_id) return 0;
        g_gdc_last_id = g_gdc_next_id++;
        g_gdc_active_id = g_gdc_last_id;
        g_gdc_active_age = 0;
        g_gdc_served = 0;
        g_gdc_last_bytes = 0;
        gdc_exec(cpu, cpu->r[4], cpu->r[5]);
        /* Tell the driver its command finished. It registered a completion
         * callback and is waiting on the drive's interrupt, so finishing
         * quietly leaves it waiting forever. */
        dc_gdrom_signal_complete(sh4_get_hardware());
        return (int)g_gdc_last_id;
    }
    case 1: {   /* GetCmdStat(id, stat[4]).
                 * 0 NO_ACTIVE, 1 PROCESSING, 2 COMPLETED, 3 ABORTED. Callers
                 * spin while PROCESSING and treat anything but COMPLETED as a
                 * failure - returning 0 here made every command look like it
                 * had never been queued, so the game retried CMD_INIT forever. */
        if (cpu->r[5]) {
            for (int i = 0; i < 4; i++)
                sh4_write32(cpu, cpu->r[5] + i * 4, 0);
        }
        /* Id 0 is what a refused ReqCmd returns: no such request. */
        if (cpu->r[4] == 0) return 0;   /* NO_ACTIVE */
        /* Report PROCESSING once, then COMPLETED. A driver written against a
         * real drive watches for the busy->done transition; handing it
         * COMPLETED on the first ask means that edge never happens, and the
         * ones that latch state on it just reissue the command forever. */
        if (cpu->r[4] != g_gdc_reported_id && !g_gdc_served) {
            g_gdc_reported_id = cpu->r[4];
            return 1;   /* PROCESSING */
        }
        /* stat[2] is the transfer count; streaming readers (CRI ADXF) take
         * their progress from it, and zero means "nothing arrived yet". */
        if (cpu->r[5] && cpu->r[4] == g_gdc_last_id)
            sh4_write32(cpu, cpu->r[5] + 8, g_gdc_last_bytes);
        if (cpu->r[4] == g_gdc_active_id) g_gdc_active_id = 0;
        return 2;   /* COMPLETED */
    }
    case 2:     /* ExecServer - the busy->done edge a polling driver waits for */
        g_gdc_served = 1;
        /* A caller that never asks for the result must not wedge the drive. */
        if (g_gdc_active_id && ++g_gdc_active_age > 30) g_gdc_active_id = 0;
        return 0;
    case 3:     /* InitSystem */
        g_gdc_next_id = 1;
        g_gdc_active_id = 0;
        return 0;
    case 8:     /* AbortCommand(id) */
    case 9:     /* Reset */
        g_gdc_active_id = 0;    /* nothing is left to collect */
        return 0;
    case 5: {   /* G1DmaEnd(func, param): called from the driver's interrupt
                 * handler. Acknowledges the transfer-end interrupt, then runs
                 * the caller's function. Without the acknowledge the interrupt
                 * stays pending and is taken again as soon as it returns. */
        extern void sh4_call_indirect(SH4CPU *cpu);
        uint32_t fn = cpu->r[4], arg = cpu->r[5];
        dc_hw_write32(sh4_get_hardware(), 0x005F6900, 1u << 14);
        if (fn) {
            uint32_t pr = cpu->pr;
            cpu->r[4] = arg;
            cpu->pc = fn;
            sh4_call_indirect(cpu);
            cpu->pr = pr;
        }
        return 0;
    }
    case 4:     /* GetDrvStat(stat[2]): standby, and a GD-ROM in the drive */
        if (cpu->r[4]) {
            /* Drive status: 0 busy, 1 pause, 2 standby, 3 play, 4 seek,
             * 5 scan, 6 open, 7 no disc, 8 retry, 9 error.
             * Disc type: 0x00 CDDA, 0x10 CDROM, 0x20 XA, 0x30 CDI, 0x80 GDROM. */
            sh4_write32(cpu, cpu->r[4], 2);        /* standby: disc in, idle */
            sh4_write32(cpu, cpu->r[4] + 4, 0x80); /* GD-ROM */
        }
        return 0;
    default:
        return 0;
    }
}

bool sh4_bios_syscall(SH4CPU *cpu) {
    uint32_t pc = cpu->pc & 0x1FFFFFFF;
    uint32_t vec = pc | 0x8C000000u;
    if (vec < BIOS_VEC_FIRST || vec > BIOS_VEC_LAST)
        return false;

    int result;
    switch (vec) {
    case BIOS_VEC_SYSINFO:  result = syscall_sysinfo(cpu);  break;
    case BIOS_VEC_ROMFONT:  result = syscall_romfont(cpu);  break;
    case BIOS_VEC_FLASHROM: result = syscall_flashrom(cpu); break;
    case BIOS_VEC_GDROM:    result = syscall_gdrom(cpu);    break;
    default:                return false;
    }

    cpu->r[0] = (uint32_t)result;
    /* The thunk reached us with `jmp`, so the return address is still in pr and
     * our C caller returns there naturally. */
    return true;
}
