# Rockbox on the YP-R0 without Linux: design and rules

Experimental. Loaded into RAM from the running Linux, never flashed. A reset
brings back the normal system.

## Safety rules (no exceptions)
1. No code for the internal flash: no access to the NFC at 0x7FFF0000 or
   0xE3FDB000, no driver, no "disabled" code.
2. Power chip (AS3543): every write goes through `pmu_write()` in
   `ascodec-ypr0n.c`, which has a fixed list of register, sub-register and
   allowed values. Everything else is refused and logged. Never on the list:
   supply voltages (0x17, 0x18), charger (0x19) and any value Samsung or
   hosted Rockbox does not write. No other file touches I2C address 0x46.
3. PLLs, CPU speed and voltage (GPIO1_9), and the memory controller (ESDCTL)
   are left as found. Clock gates may be switched on, and off only for clocks
   a driver switched on itself.
   The one exception among the CCM's shared registers: sleep levels 2 and 3
   set CCDR bit 17 (IPU_HS_MASK, CCM + 0x04) while the display clock is off.
   It is a handshake mask, no clock setting, and Samsung's kernel writes it.
4. SD card: read only. The write path does not exist unless built with
   `-DYPR0N_SD_WRITE`, which is off by default, and then does nothing unless
   `/.rocknative/allow-writes` is on the card. See "Writing to the card".
5. The hardware watchdog (WDOG1, 0xC3F98000) is armed by the loader and fed
   only by the main loop. A hang resets the player.
6. Start only without external power and with at least 40% battery.
7. Audio starts muted and at a low volume.
8. Every wait loop has a time limit.

## Memory
RAM 64 MB at 0x40000000. The image is loaded and entered at 0x40008000, at most
4 MB on disk; MMU, L1 and L2 off, interrupts off, r0=0, r1=0x627,
r2=0x40000100 (as Samsung's bootloader MBoot does). Hand-over data for our own
loader is at 0x40004000, see `loader-info.h`: magic "R0NL", version, start
stage, battery mV, framebuffer address, flags. The image must also run without
it. The 64 kB at 0x40410000 hold the RAM log: three copies of
magic, length, checksum; not cleared at start.

## Layout
SoC code in `firmware/target/arm/imx37/`, board code in
`firmware/target/arm/imx37/ypr0n/`. Target name `samsungypr0n`, define
`SAMSUNG_YPR0N`, `CONFIG_CPU IMX37`, config file
`firmware/export/config/samsungypr0n.h`. Hosted `SAMSUNG_YPR0` is not changed.
- Bootloader build (`--type=b`): the test program, `bootloader/ypr0n.c`, with
  the stages below.
- Normal build: Rockbox itself, everything from the SD card (`/.rocknative` on
  the card).
  Plugins and codecs run with full rights, so the build puts a CRC32 behind
  each (`tools/addcrc.pl`) and `firmware/lc-rock.c` refuses a file without a
  right one before anything in it runs. `battery_levels.cfg` is ignored. If the
  power chip isn't recognised Rockbox says so and restarts after 10 seconds.
  The same when the battery couldn't be measured for a minute
  (`powermgmt-ypr0n.c`).

## Interfaces between the parts
| File | Offers |
|---|---|
| `imx37/imx37.h` | base addresses, `REG32(a)`, interrupt numbers |
| `imx37/tzic-imx37.c/.h` | `tzic_enable_int(int irq, int prio, void (*fn)(void))`, `tzic_disable_int(int irq)` |
| `imx37/ccm-imx37.c/.h` | `ccm_gate(int gate, bool on)`, `ccm_get_ahb/ipg/perclk()` |
| `imx37/gpio-imx37.c/.h` | `gpio_read(port, pin)`, `gpio_write`, `gpio_dir`, `iomux_set(pad, mode, ctl)`, GPIO interrupts |
| `imx37/i2c-imx37.c/.h` | `i2c_read(bus, addr, reg, buf, n)`, `i2c_write(...)`, returns < 0 on error; time limits |
| `imx37/sdma-imx37.c/.h` | same calls as `imx31/sdma-imx31.h` |
| `imx37/system-imx37.c`, `timer`, `kernel`, `crt0.S`, `app.lds`, `boot.lds` | start, caches incl. L2, `udelay`, tick, `wdt_arm/feed`, `system_reboot`, exceptions with a readable screen and RAM log |
| `ypr0n/ascodec-ypr0n.c` | `ascodec_read/write` as in Rockbox, on top of `pmu_write()` |
| `ypr0n/button-ypr0n.c`, `backlight-`, `power-`, `powermgmt-`, `adc-`, `rtc-` | the usual Rockbox target calls |
| `ypr0n/lcd-ypr0n.c`, `lcd-spi-`, `lcd-ipu-` | slow SPI path first, IPU second |
| `ypr0n/sd-ypr0n.c` | eSDHC1 behind Rockbox's `sd_*`/`storage` calls |
| `ypr0n/pcm-ypr0n.c`, `audiohw` glue | SSI, AUDMUX, SDMA |
| `imx37/sleep-imx37.c` | `imx37_sleep()`, called only from its own stage |

## Stages of the test program
Each is a separate start menu entry and proves only itself.
0. hello: draws into Linux's framebuffer, feeds the watchdog, buttons on the
   screen, Power = reset. Nothing else is set up.
1. core: MMU, caches, interrupts, tick, I2C reads, battery, clock.
2. screen: own screen setup, SPI, then IPU.
3. sd: read-only card test with checksums.
4. audio: quiet tone, muted first, Up/Down volume within a low limit.
5. sleep: wait mode, then deep sleep, woken by the power button.
   Linux proves only the deep sleep. Its idle loop never uses wait mode:
   mxc_clocks_init (0xC000B914) sets mxc_jtag_enabled, so arch_idle
   (0xC0023B50) returns at once and the CPU spins. So level 2 (wait mode with
   the core's power off) is code that Samsung wrote but never ran here.
6. Rockbox.

Every stage writes its results to the RAM log. The next Linux start copies it
to `/mnt/media0/native-log.txt`.

## Clock gates
On the real bus an access to a block without its clock may hang. So a driver
switches on every clock of its block before the first access, also those that
Linux happens to leave on, and `ccm_gate()` reads the gate back before it
returns. The gates are from the clock table in the player's kernel (0xC022A6F8
and on): the block's own clock, and of the clocks it depends on those that the
kernel ever switches fully off. "Linux" is the state it leaves in the
emulator's `linux.snap`: 0 off, 1 on while running, 3 on.

In the order of the first access:

| Block | Address | Gate | Linux | Switched on by |
|---|---|---|---|---|
| WDOG1 | 0xC3F98000 | none in the table; the kernel asks for a `wdog_clk` and finds none | - | - |
| CCM | 0xE3F8C000 | none | - | - |
| GPT | 0xC3FA0000 | CCGR2.CG8, CG7 | 3, 0 | `gpt_start()` |
| RAM log, console | RAM; the picture is the IPU's work | none | - | - |
| ARM platform | 0xB0404000 | none | - | - |
| **GPC** | 0xE3F90000 | **CCGR5.CG15** | **0** | `system_wfi_is_wait()`, stays on; also `imx37_sleep()` |
| TZIC | 0xB0800000 | none | - | - |
| GPIO1-3 | 0xC3F84000, 88000, 8C000 | none | - | - |
| L2 | 0xB0000000 | none | - | - |
| I2C2 (power chip) | 0xE3FC4000 | CCGR1.CG15 | 0 | `i2c_init()`, `transfer()`, off again after each |
| IOMUX | 0xC3FA8000 | none | - | - |
| PLL1-3, only read | 0xE3F80000, 84000, 88000 | none | - | - |
| **eSDHC1** | 0xC0004000 | CCGR2.CG13, CG14 | 0, 0 | `esdhc_clock_init()` |
| | | **CCGR1.CG1 (TMAX2)** | **0** | the same |
| | | CCGR5.CG1 (SPBA) | 3 | the same |
| IPU | 0x9E000000-0x9F0FFFFF | CCGR4.CG15 | 3 | looked at first in `ipu_is_running()`, `ipu_stop()` and `lp_for_level()`, on in `ipu_clocks()` |
| | | CCGR5.CG12, CG4, CCGR0.CG12 | 3, 3, 3 | the same |
| CSPI3 (panel) | 0xE3FA8000 | CCGR4.CG11, CG12 | 0, 0 | `spi_open()`, off again in `spi_close()` |
| SPBA | 0xC003C000 | CCGR5.CG1 | 3 | `audio_ypr0n_init()` |
| AUDMUX | 0xE3FD0000 | none | - | - |
| SSI2 | 0xC0014000 | CCGR3.CG9, CG10, CCGR5.CG1 | 0, 0, 3 | `audio_ypr0n_init()` |
| SDMA | 0xC3FB4000 | CCGR5.CG0, CG1 | 3, 3 | `sdma_init()` |
| ESDCTL, only read, sleep level 3 | 0xE3FD9000 | none | - | - |
| SRTC, sleep | 0xC3FA4000 | CCGR4.CG13 | 3 | `imx37_sleep()` |

"None" means that the kernel uses the block without a clock of that name, not
that somebody has tried it with every gate off. The bus clocks behind it
(CCGR0.CG0-2, CG12-14, CCGR5.CG12-14) are never switched fully off by Linux and
not touched here. Not used at all: UART, I2C1, SSI1, CSPI1/2, EPIT, PWM, KPP,
USB, IIM, SRC, M4IF. Crash reports and the debug screens only use blocks that
are on by then.

## I2C buses

| Bus | Controller | Interrupt | Clock gate | Pads | Devices |
|---|---|---|---|---|---|
| `I2C_BUS_PMU` (I2C2) | 0xE3FC4000 | 63 | CCGR1.CG15 | GPIO1_0 clock, GPIO1_1 data: mux 0x210/0x214 = 0x12, control 0x468/0x46C = 0x1EC, input select 48/49 = 1 | AS3543 (0x46) |
| `I2C_BUS_RADIO` (I2C1) | 0xE3FC8000 | 62 | CCGR1.CG14 | GPIO2_12 clock, GPIO2_13 data: mux 0x104/0x108 = 0, control 0x364/0x368 = 0xA8, input select 46/47 = 1 | radio (0x10), cable detector (0x25) |

Evidence:
- MBoot 0x11EB8 drives GPIO1 pins 0 and 1 by hand (base 0xC3F84000 from
  0x11F08, mux registers 0xC3FA8210/214), and 0x12274 sends 0x8C (0x46 << 1)
  over them.
- Kernel 0xC00275BC, `gpio_i2c_active(0)` and `(1)`: the pad settings above.
- Kernel 0xC022D50C: the first I2C controller is 0xE3FC8000, interrupt 62, the
  second 0xE3FC4000. The player's log shows the radio on adapter 0.
- `hosted/samsungypr/ypr0/gpio-target.h`: the same pins for the AS3543 and the
  radio.

At every start register 0x20 (design version) is read twice and compared with
what the loader read under Linux (`pmu_version` in loader-info.h). If that is
missing or different, all writes to the chip are refused until the next start.

## Writing to the card
Only in a build with `-DYPR0N_SD_WRITE` (never in the test program), and only
if the file `/.rocknative/allow-writes` is there at the start. Otherwise no
write command is sent.

What may change: files and folders in `/.rocknative`, and in `/Playlists` if
that exists. These two folders themselves can't be removed or renamed.

Four layers, each of which refuses on its own:
1. `file.c`, `dir.c`: the path (`path_is_writable_internal()`). `EROFS` for
   everything elsewhere.
2. `sd-guard.c`: the sector. At the start it reads both FATs and all folders,
   and keeps for each cluster whether it is used and whether it is ours. File
   data only goes to clusters which are ours or free; FAT and folder sectors
   are compared with the card, and only entries which are ours may change.
   Partition table, boot sector, root folder and all else are refused.
3. `sdmmc_host.c`: writes only come from the guard.
4. `sd-ypr0n.c`: the command filter. CMD24 and CMD25 pass, erase, lock, CSD,
   CID and write protect commands never do.

Each write: status, CRC, busy with a time limit, CMD13. FAT and folder sectors
are read back. At most three tries, then writing is off until the next start,
with one message. Panic and exceptions switch it off first.

It stays read only, with a message, if: not FAT32, the dirty or error flag is
set, the FATs differ in more than one sector, the folders have a mistake, the
card is write protected, or less than 2 MB is free. Also when it gets full
while in use.

Power loss: after each sector the card must be in order. `cache_barrier()` in
`fat.c` puts out what something else depends on; what is dirty at the same time
may be written in any order. A file which is written again keeps its old
contents until it is closed, so there is the old or the new one. What waits to
be saved goes out within about 5 seconds.

What remains after a cut: lost clusters and parts of long names, which do no
harm and which a disk check on a computer clears. One FAT sector which differs
from its copy, and one file with two names, are put right at the next start.
When a file is renamed over another one whose entry is in another sector, a cut
in between keeps the old one and loses the new one.

The second FAT is written and read back before the first one, so that a card
which stores something else spoils the copy that nobody reads. At the start one
free cluster is written and read back before anything that matters is. Before
data goes to a free cluster, its FAT entry is read from the card again. A card
that is still storing something isn't started over; if that takes more than 10
seconds it counts as gone.

**This can still cost other files.** If the power goes while the card writes,
the sector may be half old and half new. Cards also store in blocks of flash
which are much larger than a sector, and move what is around it. So a cut at
the wrong moment can damage files that Rockbox never touched, as with any
device that writes to a card. No software on the player can prevent that: keep
a copy of the music.

All of `/Playlists` counts as Rockbox's own, also what was put there by
somebody else: Rockbox may replace and delete it.

What the guard can't see: whether data goes to the right one of our own files,
and whether a cluster that is freed is still used elsewhere in our folders. A
sector which the card itself wrote by half, or lost from its own cache, can
only be noticed at the next start.

Not saved: the database (it can't be built on this player).
