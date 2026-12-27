#include <errno.h>
void emu_reset(void);
#include "rockmacros.h"
#include "defs.h"
#include "regs.h"
#include "mem.h"
#include "hw.h"
#include "lcd-gb.h"
#include "rtc-gb.h"
#include "save.h"
#include "sound.h"
#include "loader.h"
#include "lib/helper.h"

/* From http://www.semis.demon.co.uk/Gameboy/Gbspec.txt (4/17/2007)
 * Cartridge type:
 *          0 - ROM ONLY                12 - ROM+MBC3+RAM
 *          1 - ROM+MBC1                13 - ROM+MBC3+RAM+BATT
 *          2 - ROM+MBC1+RAM            19 - ROM+MBC5
 *          3 - ROM+MBC1+RAM+BATT       1A - ROM+MBC5+RAM
 *          5 - ROM+MBC2                1B - ROM+MBC5+RAM+BATT
 *          6 - ROM+MBC2+BATTERY        1C - ROM+MBC5+RUMBLE
 *          8 - ROM+RAM                 1D - ROM+MBC5+RUMBLE+SRAM
 *          9 - ROM+RAM+BATTERY         1E - ROM+MBC5+RUMBLE+SRAM+BATT
 *          B - ROM+MMM01               1F - Pocket Camera
 *          C - ROM+MMM01+SRAM          FD - Bandai TAMA5
 *          D - ROM+MMM01+SRAM+BATT     FE - Hudson HuC-3
 *          F - ROM+MBC3+TIMER+BATT     FF - Hudson HuC-1
 *         10 - ROM+MBC3+TIMER+RAM+BATT
 *         11 - ROM+MBC3
 */

static const int mbc_table[256] =
{
    MBC_NONE,
    MBC_MBC1,
    MBC_MBC1,
    MBC_MBC1 | MBC_BAT,
    0,
    MBC_MBC2,
    MBC_MBC2 | MBC_BAT,
    0,
    0,
    MBC_BAT,
    0,
    0,
    0,
    MBC_BAT, 
    0, 
    MBC_MBC3 | MBC_BAT | MBC_RTC,
    MBC_MBC3 | MBC_BAT | MBC_RTC,
    MBC_MBC3, 
    MBC_MBC3, 
    MBC_MBC3 | MBC_BAT,
    0,
    0, 
    0, 
    0, 
    0,
    MBC_MBC5, 
    MBC_MBC5,
    MBC_MBC5 | MBC_BAT, 
    MBC_RUMBLE, 
    MBC_RUMBLE, 
    MBC_RUMBLE | MBC_BAT,
    0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,

    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,

    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,

    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 
    MBC_HUC3, 
    MBC_HUC1
};

static const unsigned short romsize_table[56] =
{
    2,   4,   8,  16,  32,  64, 128, 256,
    512, 0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0, 128, 128, 128,   0
    /* 0, 0, 0, 0, 72, 80, 96  -- actual values but bad to use these! */
};

/* Ram size should be no larger then 16 banks 1Mbit */
/* The place to go on from (<prefix>.auto) starts with this header. It goes
 * only with the cartridge save whose CRC is in it, and the same ROM. */
struct place_hdr
{
    char magic[4];              /* "YPRA" */
    uint32_t sav_crc, rom_crc, rom_size;
};
static struct place_hdr place_now;

static const unsigned char ramsize_table[5] =
{
    0, 1, 1, 4, 16
};

static const char *romfile;
static char sramfile[500];
static char rtcfile[500];
static char snfile[500];
static char saveprefix[500];

static int forcebatt, nobatt;
static int forcedmg;

static int memfill = -1, memrand = -1;

static void initmem(void *mem, int size)
{
    char *p = mem;
    if (memrand >= 0)
    {
        srand(memrand ? memrand : -6 ); /* time(0)); */
        while(size--) *(p++) = rand();
    }
    else if (memfill >= 0)
        memset(p, memfill, size);
}

static byte *loadfile(int fd, int *len)
{
    byte *d;

    *len=lseek(fd,0,SEEK_END);
    d=malloc((*len)*sizeof(char)+64);
    if(d==0)
    {
        die("Not enough memory");
        return 0;
    }
    lseek(fd,0,SEEK_SET);
    
    read(fd, d, *len);

    return d;
}

static int rom_load(void)
{
    int fd;
    byte c, *data, *header;
    int len = 0, rlen;

    fd = open(romfile, O_RDONLY);
    
    if (fd<0)
    {
      die("cannot open rom file %s", romfile);
      return 1;
    }

    data = loadfile(fd, &len);
    close(fd);
    if(data==0)
    {
        die("Not Enough Memory");
        return 1;
    }
    header = data; /* no zip. = decompress(data, &len); */
    place_now.rom_crc = rb->crc_32(header, 0x150, 0xffffffff);
    place_now.rom_size = len;
    
    memcpy(rom.name, header+0x0134, 16);
    if (rom.name[14] & 0x80) rom.name[14] = 0;
    if (rom.name[15] & 0x80) rom.name[15] = 0;
    rom.name[16] = 0;

    c = header[0x0147];
    mbc.type = mbc_table[c]&(MBC_MBC1|MBC_MBC2|MBC_MBC3|MBC_MBC5|MBC_RUMBLE|MBC_HUC1|MBC_HUC3);
    mbc.batt = ((mbc_table[c]&MBC_BAT) && !nobatt) || forcebatt;
    rtc.batt = mbc_table[c]&MBC_RTC;

    if(header[0x0148]<10 || (header[0x0148]>51 && header[0x0148]<55))
        mbc.romsize = romsize_table[header[0x0148]];
    else
    {
        die("unknown ROM size %02X\n", header[0x0148]);
        return 1;
    }
    
    if(header[0x0149]<5)
        mbc.ramsize = ramsize_table[header[0x0149]];
    else
    {
        die("unknown SRAM size %02X\n", header[0x0149]);
        return 1;
    }

    rlen = 16384 * mbc.romsize;
    rom.bank = (void *) data; /* realloc(data, rlen); */
    if (rlen > len) memset(rom.bank[0]+len, 0xff, rlen - len);

    /* This is the size of the ram on the cartridge
     * See http://www.semis.demon.co.uk/Gameboy/Gbspec.txt
     * for a full description. (8192*number of banks)
     */
    ram.sbank = malloc(8192 * mbc.ramsize);
    if(ram.sbank==0 && mbc.ramsize!=0)
    {
        die("Not enough Memory");
        return 1;
    }

    /* ram.ibank = malloc(4096*8); */

    initmem(ram.sbank, 8192 * mbc.ramsize);
    initmem(ram.ibank, 4096 * 8);

    mbc.rombank = 1;
    mbc.rambank = 0;

    c = header[0x0143];
        hw.cgb = ((c == 0x80) || (c == 0xc0)) && !forcedmg;

    return 0;
}

/* A new file is written first and renamed over the old one, so a flat battery
 * or a full card cannot ruin the old save. size < 0: the size is not known. */
static int save_new(const char *file, void (*put)(int fd), long size)
{
    char tmp[sizeof(sramfile) + 4];
    int fd, ok;

    snprintf(tmp, sizeof(tmp), "%s.tmp", file);
    fd = open(tmp, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    if (fd < 0) return -1;
    put(fd);
    ok = size < 0 || (long)lseek(fd, 0, SEEK_END) == size;
    ok = close(fd) == 0 && ok;
    if (ok && rb->rename(tmp, file) == 0)
        return 0;
    rb->remove(tmp);
    return -1;
}

static void put_sram(int fd) { write(fd, ram.sbank, 8192*mbc.ramsize); }
static void put_rtc(int fd) { rtc_save_internal(fd); }
static void put_place(int fd) { write(fd, &place_now, sizeof(place_now)); savestate(fd); }

static uint32_t sram_crc(void)
{
    return rb->crc_32(ram.sbank, 8192*mbc.ramsize, 0xffffffff);
}

static uint32_t sram_crc_saved;

static int sram_load(void)
{
    int fd;

    if (!mbc.batt || !*sramfile) return -1;

    /* Consider sram loaded at this point, even if file doesn't exist */
    ram.loaded = 1;

    fd = open(sramfile, O_RDONLY);
    if (fd<0)
    {
        /* there, but it cannot be opened: not written over */
        if (rb->file_exists(sramfile))
        {
            ram.loaded = 0;
            rb->splash(HZ*3, "The save file could not be read: it will not be written over");
        }
        else if (mbc.ramsize)
        {
            /* a new save: starts empty; nothing is written until the game changes it */
            memset(ram.sbank, 0, 8192*mbc.ramsize);
            sram_crc_saved = sram_crc();    /* only a change by the game is written */
        }
        return -1;
    }
    /* a short save is not written over either */
    if (read(fd,ram.sbank, 8192*mbc.ramsize) != 8192*mbc.ramsize)
        ram.loaded = 0;
    close(fd);
    if (!ram.loaded)
        rb->splash(HZ*3, "The save file could not be read: it will not be written over");
    if (mbc.ramsize)
        sram_crc_saved = sram_crc();

    return 0;
}


static int sram_save(void)
{
    uint32_t crc;

    /* If we crash before we ever loaded sram, DO NOT SAVE! */
    if (!mbc.batt || !ram.loaded || !mbc.ramsize)
        return -1;
    crc = sram_crc();
    if (crc == sram_crc_saved)
        return 0;
    if (save_new(sramfile, put_sram, 8192*mbc.ramsize) < 0)
        return -1;
    sram_crc_saved = crc;
    return 0;
}

/* Called often. The cartridge save is written once it has not changed for
 * 5 seconds: a game that is still writing does not write the card. */
void sram_autosave(void)
{
    static uint32_t seen;
    static long tick;
    static bool warned;
    long now = *rb->current_tick;
    uint32_t crc;

    if (!mbc.batt || !ram.loaded || !mbc.ramsize || TIME_BEFORE(now, tick + 5*HZ))
        return;
    tick = now;
    crc = sram_crc();
    if (crc == seen && crc != sram_crc_saved)
    {
        if (sram_save() < 0)
        {
            if (!warned)    /* once per failing streak, not every try */
            {
                warned = true;
                rb->splash(HZ*2, "Could not write the save file");
            }
        }
        else
            warned = false;
    }
    seen = crc;
}

static void rtc_save(void)
{
    if (!rtc.batt) return;
    if (save_new(rtcfile, put_rtc, -1) < 0)
        rb->splash(HZ*2, "Could not save the clock");
}

static void rtc_load(void)
{
    int fd;
    if (!rtc.batt) return;
    if ((fd = open(rtcfile, O_RDONLY))<0) return;
    rtc_load_internal(fd);
    close(fd);
}

/* size of a place file, as savestate() writes it */
long sn_size(void)
{
    int irl = hw.cgb ? 8 : 2;
    int vrl = hw.cgb ? 4 : 2;
    return 4096L * (1 + irl + vrl + (mbc.ramsize << 1));
}

/* the place to go on from: written when the game is left, after the save */
void sn_save(void)
{
    uint32_t crc = (mbc.batt && mbc.ramsize) ? sram_crc() : 0;

    if (mbc.batt && !ram.loaded) return;
    /* the save on the card must be the one in memory, or the place would
     * not match it at the next start */
    if (mbc.batt && mbc.ramsize && crc != sram_crc_saved) return;
    place_now.magic[0] = 'Y'; place_now.magic[1] = 'P';
    place_now.magic[2] = 'R'; place_now.magic[3] = 'A';
    place_now.sav_crc = crc;
    save_new(snfile, put_place, sizeof(place_now) + sn_size());
}

/* the place to go on from, read at the start. 1: loaded, 0: none or not for
 * this save (nothing touched), -1: it failed half way (the emulator must be
 * started again). The save on the card always wins. */
int sn_load(void)
{
    struct place_hdr h;
    uint32_t crc = (mbc.batt && mbc.ramsize) ? sram_crc() : 0;
    int fd, ok = 0;

    if ((fd = open(snfile, O_RDONLY)) < 0)
        return 0;
    if (read(fd, &h, sizeof(h)) != sizeof(h) ||
        h.magic[0] != 'Y' || h.magic[1] != 'P' || h.magic[2] != 'R' || h.magic[3] != 'A' ||
        h.sav_crc != crc || h.rom_crc != place_now.rom_crc || h.rom_size != place_now.rom_size ||
        (long)lseek(fd, 0, SEEK_END) != (long)sizeof(h) + sn_size())
    {
        close(fd);
        return 0;
    }
    lseek(fd, sizeof(h), SEEK_SET);
    ok = loadstate(fd) == 0;
    close(fd);
    if (!ok)
    {
        rb->splash(HZ*3, "The saved place could not be read: starting from the save");
        return -1;
    }
    return 1;
}

void cleanup(void)
{
    if (sram_save() < 0 && mbc.batt && ram.loaded && mbc.ramsize &&
        errno != EROFS) /* else the core has said so */
        rb->splash(HZ*2, "Could not save the game");
    rtc_save();
    /* Quit, Power off and sleep all end here: the place to go on from */
    sn_save();
    /* IDEA - if error, write emergency savestate..? */
}

void loader_init(const char *s)
{
    romfile = s;
    if(rom_load())
        return;
    
    snprintf(saveprefix, 499, "%s/%s", savedir, rom.name);

    strcpy(sramfile, saveprefix);
    strcat(sramfile, ".sav");

    strcpy(rtcfile, saveprefix);
    strcat(rtcfile, ".rtc");
    strcpy(snfile, saveprefix);
    strcat(snfile, ".auto");   /* the place to go on from: not the owner's .sn */
    
    sram_load();
    if (mbc.batt)
        warn_no_saves();
}

/* before the menu opens: a power off in the menu then loses nothing */
void save_before_menu(void)
{
    sram_save();
    rtc_save();
    sn_save();
}

/* the game is started from its save (no place, or the place failed): the
 * clock is taken from .rtc once, here */
int resume_game(void)
{
    int r = sn_load();
    if (r < 0)
    {
        emu_reset();
        sram_load();
    }
    rtc_load();
    return r;
}

/* the game is restarted from its save, after a slot or place could not be read
 * part way (the memory may be half filled) */
void reload_save(void)
{
    emu_reset();
    sram_load();
    rtc_load();
}

/* the owner's .sn from the old version: a raw savestate, read only, shown as
 * "Old save" in the Load list when its size is the one of this game */
static void old_sn_name(char *buf, size_t n)
{
    snprintf(buf, n, "%s.sn", saveprefix);
}

bool old_sn_ok(void)
{
    char p[520];
    int fd;
    long n;

    old_sn_name(p, sizeof(p));
    if ((fd = open(p, O_RDONLY)) < 0)
        return false;
    n = (long)lseek(fd, 0, SEEK_END);
    close(fd);
    return n == sn_size();
}

int old_sn_load(void)
{
    char p[520];
    int fd, r;

    old_sn_name(p, sizeof(p));
    if (!old_sn_ok())
        return -1;
    fd = open(p, O_RDONLY);
    if (fd < 0)
        return -1;
    r = loadstate(fd);
    close(fd);
    if (r != 0)
    {
        reload_save();
        return -1;
    }
    rtc_load();
    return 0;
}
