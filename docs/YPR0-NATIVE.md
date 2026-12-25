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
   `-DYPR0N_SD_WRITE`, which is off by default.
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
