# The internal flash of the YP-R0, read only

Only in a build with `-DYPR0N_FLASH_READ` (off by default). Nothing here can program or erase. **Everything below was
only tried on a modelled chip in an emulator, never on a player.**

| File | Job |
|---|---|
| `imx37/nfc-imx37.c` | the controller: reads a page, says which sectors are damaged |
| `imx37/ypr0n/ftl-ypr0n.c` | finds the page that has a sector |
| `imx37/ypr0n/flash-ypr0n.c` | internal storage (stl3) as a drive that can only be read |
| `imx37/ypr0n/test/flash/` | the chip's model and the tests |

The format was worked out by looking at how Samsung's code behaves and what it leaves on a modelled chip. No code was
taken from it. Rockbox's driver for the iPod nano 2G is for an older relative with other tables, and wasn't used.

## The format, "W122"
- **Page:** 4096 bytes, 8 sectors of 512. Each sector has spare bytes and its own error correction (up to 8 bits). The
  software uses the first word of the spare bytes of sectors 1 to 5, called word 0 to 4 here. 128 pages are a block.
- **Bank:** 4096 blocks. A 2 GB chip is one bank, a stacked 4 GB chip two.
- **Virtual block:** the same block of all banks together. Its pages take turns: page p is on bank p mod banks.
- **Block 0:** MBoot, and of each bank: page 126, four bytes for blocks 1 to 4 (1: that one is bad). Page 127 of bank 0
  starts with "W122".
- **Blocks 1 to 4:** the bank table, one copy per block. Word 0 is its age, which counts *down*, and byte 0 of word 1 is
  0. The lowest age counts. It has a bit per 8 blocks (1: all good), and a list in which entry n is the block that
  spare block 5 + n replaces. Of all banks, the table with the highest change count says which 18 virtual blocks
  have the maps.
- **Map blocks:** 16 for the maps, one for changes in the logs only, one idle. Each has pages in order, with the same age
  and status as above. The page with the lowest age of all has the current state: where each map is, the free
  blocks and the logs. Map m has the logical blocks m, m + 16, m + 32...
- **Logs:** up to 12 logical blocks have a log, a virtual block with pages that are newer than those in the block itself.
  Word 0 of a page says which page of the logical block it is, and the last one with the same number counts. Words 1
  and 2 are `0f` for each sector. The last page of one write ends in `00` instead.
- **Partitions**, in sectors of the total T: stl3 (internal storage) from 0, stl1 (settings, 1 MB) from T - 133120, stl2
  (NEO-GHOST, 64 MB) from T - 131072. Only stl3 can be read here.

MBoot opens the flash at each start, before anything else runs, and repairs what a loss of power left. Linux gets the
result from MBoot in memory. Our driver works it out again from the flash.

## The controller is closed
MBoot leaves its write protection off. So its three pages (0x7fff0000, 0x7fff1000, 0xe3fdb000) are not mapped at all, or
with `-DYPR0N_FLASH_READ` in a domain of their own (1) that is off: any access stops the program. Only `nfc-imx37.c`
switches it on, around one page or the opening, without letting another thread run. Then 0xe3fdb000 is seen at 0x7fff2000.
Nothing else is in these pages: the memory controller has 0xe3fd8000 and 0xe3fd9000. `ypr0n/test/flash-closed.py` checks
the page tables of a running image. Not covered: the moments with the MMU off, in `crt0.S`, stage 0 and the jump out of
the start menu.

## When it refuses
There are no checksums. So ftl_open() wants all of this to be true, and else gives up with a reason in the RAM log:
- known chip, controller as MBoot sets it, all chips locked
- every table readable, ages in the page and in its spare bytes the same, no age twice
- every virtual block has exactly one job: a map, idle, free, a log or a logical block. None twice, none missing.
- after the last page of each map there is nothing, and each log ends with a finished write

A page that nobody wrote yet is given as it is, all `ff`, as Samsung's code does. If a page of a log is empty that had data
when the flash was opened, that is a read error. After one time-out of the controller nothing more is asked, everything
is a read error, until the flash is opened again.

Pages of a log and of data must also carry their own number. A sector beyond repair is a read error, only for that
sector. Samsung's code can give an older version of it instead.

One thing nothing on the flash confirms: which logical block a log belongs to. A wrong number there that error
correction misses would go unnoticed.

## Registers
Names and bits are from Freescale's GPL header `mxc_nd2.h`, the part for the i.MX37. All in `nfc-imx37.c`:

| Address | Written | Why |
|---|---|---|
| 0x7fff1e00 | 0x00, 0x30, 0x70, 0x90, or address byte << 16 | read, go, status, ID |
| 0x7fff1e04 | chip << 8 | which chip gets it |
| 0x7fff1e0c | 1, 2, 8, 0x10, 0x20 | command, address, page, ID, status |
| 0xe3fdb000 | 0x2 (LOCK), chip << 20, bits 16-17 as found | locks all blocks of the chip |
| 0xe3fdb014 | bit 3 on, only if it was off | error correction |
| 0xe3fdb018 | bit 31 off | done |

Also word 0 of the controller's page buffer (0x7fff0000) is cleared before an ID is read.

0xe3fdb000 is the write protection. Samsung's code writes 0x20004 | chip << 20 there with every operation, reads as
well: 4 is the *unlock* command, 2 << 16 opens the page buffer, 20-22 are the chip that is meant. The chip for commands is
chosen in 0x7fff1e04, so the unlock isn't needed for that. We write LOCK for all four chips before the first command,
read it back each time, and stop if it isn't there. The range (+4) isn't touched. The chips stay locked afterwards.
Samsung's code unlocks them itself when it runs next.

## As a USB drive
With `-DYPR0N_USB -DYPR0N_FLASH_READ` a PC gets two drives: the card as before, and internal storage, write protected.
With `-DYPR0N_FLASH_VOLUME` as well, Rockbox has it as a second drive, "Internal", only to read, and a PC doesn't get it.
Nothing at the start touches the flash. It opens when the owner goes there or plays something from it
(`apps/internal_storage.c`), with a message, in some seconds. If that fails it stays closed until the next start. If the
player stops without a normal end while it is open (a mark in the RAM, and the file `internal.open`), the next start turns
the setting "Internal Storage" off and says so. All work on the flash is done at 532 MHz and 1.05 V, without CPU pauses.

Without that option, Rockbox itself doesn't use it. `usb-ypr0n.c` opens the flash when a cable is in, before the PC is told of anything, and
closes it when USB is off again. If it is refused, `usb_storage.c` reports the card alone. Ejecting it leaves the
card's drive as it is. NEO-GHOST (stl2) and stl1 can't be reached.

The card's drive waits for that, 5 s at most: then the flash is "too slow" and the PC gets the card alone. With the 0.2 ms
a page that the model assumes it takes 0.4 s with 2 GB (1700 pages), 0.8 s with 4, 1.6 s with 8 and 3.1 s with 16 GB.
Nothing is cached. This too was only tried in the emulator, with a simulated PC.

## The first run on a player
A test program (`--type=b`) made with `make EXTRA_DEFINES="-DBOOTLOADER -ffunction-sections -fdata-sections
-DYPR0N_FLASH_READ -DYPR0N_FLASH_PROBE"`, put on the card as `ypr0n-test.r0n` and started from LightROM's test menu as
stage 1. It shows this instead of the stage. Not with a cable in or a battery below 40%. One step per start, chosen with
up, down and the middle button. Nothing remembers which one passed, so each step does those before it again and stops
at the first surprise:
1. read CCGR5 and 0xe3fdb000 to +0x18. Nothing is written.
2. lock chip 0 and read that back
3. read its ID
4. read page 127 of block 0: "W122"

Is that safe for what Linux has written? In `wmr.ko` a write is finished on the chip, or in its last page, before the
next one starts. It keeps no data for later and has no thread or timer. `nativeboot` syncs, makes all internal
partitions read only and waits a second before it leaves Linux. Nothing calls Samsung's FTL_Close(), but not at a normal
shutdown either: MBoot sorts that out at every start. Chips written by Samsung's code without a closing step were opened
by our driver too, 48 of 48 in the model. So the test menu is as safe as switching LightROM off. What the controller's
settings are after Linux is what step 1 shows. A start without Linux can show others, so step 1 has to be done there too
before Rockbox uses the flash that way.

## Not known, only the player can tell
- If the lock register reads back as written. If not, the driver refuses, without having sent a command.
- If a chip can be read while it is locked. It should, a lock is about programming and erasing.
- Which chips are in it. Known ones: Samsung D5 14, D7 55, D7 D5. Any other is refused.
- If the clock (CCGR5, field 13) is on after a start through Linux. If not it is refused.
- If the pins for ready/busy still work as MBoot left them, and how fast reading is.

## Tests
`build.sh` builds the three drivers for ARM, alone. `test_flash.py` runs them, and Samsung's own `wmr.ko` from LightROM, in
an emulator on the same modelled chip. The model counts every command.

    CC=arm-linux-gnueabi-gcc ./build.sh ours.elf
    WMR_KO=wmr.ko OURS_ELF=ours.elf python test_flash.py -j 6

`wmr.ko` is Samsung's and is not in this repository. Its WMR_Init formats a flash without "W122": never run it on
anything but the model.
