/* What runs before Linux on the YP-R0: the image MBoot loads, and the notes in
 * RAM that survive a watchdog reset. For assembler, C and mkguard.py (which
 * reads the numbers from here). GPL v2 or later. */
#ifndef GUARD_H
#define GUARD_H

/* The image. MBoot reads 4 MB to IMAGE_ADDR and jumps to its first word. */
#define IMAGE_ADDR      0x40008000
#define IMAGE_MAX       0x00400000
#define HEADER_OFFSET   0x00000100  /* struct guard_header */
#define LINUX_OFFSET    0x00001000  /* LightROM's zImage, unchanged */
#define LINUX_SIZE      0x001106ac  /* 1,115,820 bytes */
#define GUARD_OFFSET    0x00112000  /* behind the zImage, so the copy to
                                     * IMAGE_ADDR doesn't overwrite it */
#define SECOND_OFFSET   0x00113000  /* first place for the second part */

#define HEADER_MAGIC    0x54473052  /* "R0GT" in memory */
#define HEADER_VERSION  1
#define PART_LINUX      1
#define PART_SECOND     2
#define SECOND_ADDR     0x41000000  /* load address and first instruction */

/* The marker: magic, count, step, ~(magic ^ count ^ step). In the free end of
 * the RAM log's 64 kB, which MBoot and Rockbox without Linux leave alone. */
#define MARKER_ADDR     0x4041f800
#define MARKER_MAGIC    0x4b4d3052  /* "R0MK" in memory */

/* Steps. Any step but NONE and LINUX that is still there at a start means
 * that the attempt failed there. */
#define STEP_NONE       0           /* all is well */
#define STEP_MENU       1           /* set by the guard: second part started */
#define STEP_LOADING    2           /* second part: reading Rockbox */
#define STEP_ROCKBOX    3           /* second part: jumping to Rockbox */
#define STEP_CARD_LINUX 4           /* second part: Linux from the SD card */
#define STEP_RECOVERY   5           /* set by the guard: recovery started */
#define STEP_LINUX      16          /* second part: LightROM at the next start */

/* r0 for the second part */
#define REASON_KEY      1           /* Power was held */
#define REASON_FAILED   2           /* r2 = the step that failed */

#define HOLD_MS         1875        /* Power, from the guard's start. About 3.7 s
                                     * from the press; the power chip cuts at 5 */

#define WATCHDOG_SECONDS 60         /* running when the second part starts */

#ifndef __ASSEMBLER__
struct guard_header
{
    unsigned int magic, version, parts, zero;
    struct { unsigned int id, offset, size, load, crc32; } part[2];
};
struct guard_marker { unsigned int magic, count, step, check; };
#endif
#endif
