# Rockbox on the YP-R0 without Linux: design and rules

Experimental. Loaded into RAM from the running Linux, never flashed. A reset
brings back the normal system.

## Safety rules (no exceptions)
1. No code for the internal flash: no access to the NFC at 0x7FFF0000 or
   0xE3FDB000, no driver, no "disabled" code. One exception, off by default and
   only for reading: `-DYPR0N_FLASH_READ`, see YPR0-FLASH.md. Nothing that
   programs or erases, in any build.
2. Power chip (AS3543): every write goes through `pmu_write()` in
   `ascodec-ypr0n.c`, which has a fixed list of register, sub-register and
   allowed values. Everything else is refused and logged. Never on the list:
   supply voltages (0x17, 0x18), charger (0x19) and any value Samsung or
   hosted Rockbox does not write. No other file touches I2C address 0x46.
   One exception, for a start right after MBoot: the supply of the codec,
   0x18.6 = 0x68 and 0x18.7 = 0x33 and nothing else, as Samsung's kernel sets
   it at every start (AS3543Init, 0xC0181C30 to 0xC0181C4C). Only in Rockbox
   itself, not in the menu or test program, only if register 0x20 was read
   twice as 0x61, and written only if it is different.
   One more, in the menu and Rockbox but not in the test program: the charging
   current, 0x19.1, on chip 0x61 only. `charger_write()` takes three values, all
   4.20 V and all written by Samsung's r0pmu.ko: 0x0c (55 mA), 0x5c (350 mA) and
   0x5d (off). It isn't on the list, so anything else for 0x19 is refused. An old
   value that isn't one of the three is left alone (after a write of ours that
   went wrong: 0x5d or 0x0c over it), and each write is read back.
   - Both start with 0x0c (MBoot leaves 0x5c). The menu writes nothing else.
   - Rockbox (`charger_step()`, powermgmt-ypr0n.c): 0x5c when the cable is in for
     about 3 s, a PC or a charger, as Samsung does; at most once in 10 s.
   - 0x5d when the chip says "full" for a minute without a break, after 3 h 48 min
     of charging (CHARGE_LIMIT), or when something can't be read or written. The
     chip doesn't stop by itself (AS3543 datasheet 1.11, page 40). 0x5c again only
     after the cable was out; the time starts again after a minute without it.
   - 0x0c when the cable is out, and before switching off while it charges.
   - If 0x5d or 0x0c fails it is tried again every 10 s. 0x5c never is.
   - A restart goes through MBoot, which writes 0x5c. LightROM leaves it so.
3. PLLs, CPU speed and voltage (GPIO1_9), and the memory controller (ESDCTL)
   are left as found. Clock gates may be switched on, and off only for clocks
   a driver switched on itself.
   The other exception is a build with `-DYPR0N_CPUFREQ`, see "CPU speed and
   voltage": there `cpufreq-imx37.c`, and nothing else, switches between the
   two points of Samsung's kernel.
   The one exception among the CCM's shared registers: CCDR bit 17 only (IPU
   handshake mask), when the display clock goes on or off and in sleep levels
   2 and 3, in the same order as Samsung's kernel: clock on (0xC0023E64), then
   the bit cleared (0xC002591C); clock off (0xC0023E90), then the bit set
   (0xC0025944). Only `ccm_ipu_handshake()` writes CCDR, and it can't change
   another bit.
   One more, only in a build with `-DYPR0N_USB` (or `_PROBE`): bit 5 of PLL3's
   control register, by `pll3_run()` in `usb-ypr0n.c`, and bit 26 of CSCMR1, only
   from 1 to 0, by `phy_to_crystal()` there, see "USB".
4. SD card: read only, unless `/.rocknative/allow-writes` is on the card at the
   start. Without it no write command is sent. The write path is not in the
   test program, and a build with `-DYPR0N_SD_READONLY` has none at all. See
   "Writing to the card".
5. The hardware watchdog (WDOG1, 0xC3F98000) is armed by the loader and fed
   only by the main loop. A hang resets the player. Reading from the card in
   the main thread feeds it too, for at most 15 minutes, and so does waiting
   for a database that gets further.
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

`0x4041f800` holds the start marker (`marker-ypr0n.h`, 16 bytes): how far a
start came. A step that is still there at the next start has failed. Rockbox
wipes it after half a minute, when it goes to sleep or when somebody asks for a
restart or for power off.

The buttons may not work after a cold start. So Rockbox switches off after a
minute without sound if no button has been pressed since the start, but not while
the database is being built.

## Start from the menu
The start menu (`YPR0N_MENU`, at 0x41000000) calls `native_start()`. That reads
`/.rocknative/rockbox.r0n`, makes the same checks as nativeboot, and returns the
reason if one fails; nothing but the marker has changed then. Otherwise it
starts the watchdog, `native-jump.S` turns MMU, caches, interrupts and DMA off,
copies image and hand-over data, compares them and jumps. The menu needs no
other start for the two cases: from Linux and right after MBoot.

What Linux sets up once and no driver does is in `cold-ypr0n.c`: the timer's
clock source, the button and headphone pads, the clock in the chip. The codec's
supply and clock are in `audio-ypr0n.c`. All of it writes only what differs, so
after Linux nothing. To test it without starting before Linux, `native_start()`
first puts those back to MBoot's values if the menu came from Linux, and logs
what else is different from MBoot (lines after "cold: address").

### What the MMU refuses
Set up in `mmu_prepare()` before the MMU goes on, and never changed after that:
there is no code to unlock anything. Everything runs privileged, so the scheme
is APX=1, AP=01 (ARM1176 manual, table 6-1: privileged read only) and XN.

| Memory | Write | Execute |
|---|---|---|
| vectors, loader data, Rockbox's code | no | yes |
| constants, so also the list of the power chip (`pmu-list.c`) | no | no |
| page tables | no | no |
| variables, stacks, screen memory, hardware | yes | no |
| audio, codec and plugin buffer | yes | yes: plugins, codecs, overlays, gpSP's translated code |
| the same RAM through the uncached map | yes, but code and constants are not in it | no |
| PLLs (but PLL1 with `-DYPR0N_CPUFREQ`), memory controller | no | no |
| flash controller, fuses, all that isn't used | not mapped | |

A refused access ends on the crash screen with address and reason ("protected"
or "not mapped"), and then in a restart: Power, or by itself after half a
minute. If the report crashes too the restart comes at once.

The next start of Rockbox looks at the RAM log (`crash-ypr0n.c`). If the last
run ended in a panic, an exception, the restart by `battery_tick()` or the
watchdog, it adds the reason and the end of that log to `/.rocknative/crash.txt`:
version, address, thread, what is on the stack that looks like a return address.
`arm-linux-gnueabi-addr2line -fe rockbox.elf <addresses>` of the same build
gives the lines. Without `allow-writes` the reason is only shown, for two
seconds. The file starts again when it is over 32 kB. A crash while saving isn't
tried a second time. A pulled battery or a held Power button may clear the RAM,
and then there is nothing to tell. A hang with interrupts off has no address.

`/.rocknative/last-log.txt` is the whole RAM log, written over each time: at the
next start after any end that wasn't a normal switch-off (crash, watchdog, reset
pin, forced by Power), and at a normal switch-off if the card had errors (`sd:`
lines). If the card can't be written then, the start after it tries again.

This is against mistakes, not against somebody who wants to get around it:
- Plugins and codecs have full rights. Code that sets TTBR0, DACR or SCTLR on
  purpose switches it off.
- DMA doesn't go through the MMU. Two engines are mapped whose registers take any
  address: the IPU's IDMAC (screen) and the DMA in eSDHC1 (not used, the card
  goes through the data port; eSDHC2 and 3 are in the same megabyte, without a
  clock). In a build with `-DYPR0N_USB` the USB core is a third. They reach all of RAM, page tables and code included. The SDMA too, but
  it is only mapped in a build with `-DPCM_YPR0N_SDMA` or `-DYPR0N_SD_DMA`.
- The registers that must be writable can still get wrong values. The list of
  the power chip can't be changed, but code that drives I2C2 itself passes it by.
- Before `crt0.S` switches the MMU on nothing is protected.
- The RAM log, and the audio, codec and plugin buffers, can be overwritten.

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
  The same when measuring the battery has failed for a minute, or when nobody
  has tried for two minutes, as when a plugin computes without yielding
  (`powermgmt-ypr0n.c`). Such a plugin is reset by the watchdog soon after.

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
| `ypr0n/radio-ypr0n.c` | `tuner_power()`, `fmradio_i2c_read/write()` below `si4700.c`; `gpio_radio_off()` (`gpio-imx37.c`) from any context |
| `imx37/sleep-imx37.c` | `imx37_sleep()`, called from stage 5 and `ypr0n/suspend-ypr0n.c` |
| `ypr0n/suspend-ypr0n.c` | `system_suspend()` and the rest of `firmware/export/suspend.h`: sleep in Rockbox |

## Stages of the test program
Each is a separate start menu entry and proves only itself.
0. hello: draws into Linux's framebuffer, feeds the watchdog, buttons on the
   screen, Power = reset. Nothing else is set up.
1. core: MMU, caches, interrupts, tick, I2C reads, battery, clock.
2. screen: three pictures: in Linux's running setup, over SPI, with our own
   setup. The questions are asked in Linux's picture until the third one.
3. sd: read-only card test with checksums.
4. audio: a soft tone that rises to a normal level (-18 dB), muted first,
   Up/Down volume with a limit of -12 dB. The log has the registers.
5. sleep: wait mode, then deep sleep, woken by the power button.
   Linux proves only the deep sleep. Its idle loop never uses wait mode:
   mxc_clocks_init (0xC000B914) sets mxc_jtag_enabled, so arch_idle
   (0xC0023B50) returns at once and the CPU spins. So level 2 (wait mode with
   the core's power off) is code that Samsung wrote but never ran here.
6. Rockbox.

A test program built with `-DYPR0N_USB_PROBE` does something else instead of any
stage from 1 on: see "USB".

Every stage writes its results to the RAM log. The next Linux start copies it
to `/mnt/media0/native-log.txt`.

## CPU speed and voltage
Off by default: only a build with `make EXTRA_DEFINES=-DYPR0N_CPUFREQ` has it.
It needs its own plugins and refuses those of another build. Rockbox then runs
at 200 MHz and 0.85 V, and at 532 MHz and 1.05 V while it is boosted: while it
starts, for a second after a button, when it reads from the card, and when the
decoded sound runs low. `cpufreq-imx37.c`:
- Up: voltage, 300 us, PLL1. Down: PLL1, voltage. Never fast unless GPIO1
  has the pin set, never the low voltage unless the CPU is at 200 MHz.
- The CPU has 24 MHz while the PLL locks, about 0.1 ms. Interrupts are off then,
  or they would come too late for the sound's FIFO, which it fills itself
  (unless the SDMA does).
- Only the CPU runs from PLL1. If any clock is not as expected it does nothing.
- A PLL that doesn't lock within 10 ms: back to 532 MHz, and no more switching.
  If that doesn't lock either the CPU stays on the 24 MHz crystal.
- Crash (right after the interrupts are off, before the report), restart (before
  the card and USB steps), the "battery can't be measured" restart (before its
  10 s wait), power off, and 7 seconds before the watchdog restarts the player:
  high point first. A hang with interrupts off can't do that.
- Sleep starts from the high point.

On the player the test program passed: 200 MHz at 0.85 V for 25 seconds and 200
times down and up. Rockbox itself has only run this way in the emulator.

Read in the kernel, and seen when it ran in the emulator:
- Two points (table at 0xC022E578): 532 MHz at 1.05 V and 200 MHz at 0.85 V.
  `mx37_set_gp_voltage` (0xC00281B0) only drives GPIO1_9: low up to 0.85 V.
- `set_cpu_freq` (0xC0036084). Up: GPIO1_9 high, wait 100 us, then the speed.
  Down: the speed, then GPIO1_9 low, no wait.
- The speed (`_clk_cpu_set_rate`, 0xC0025CAC to 0xC0025D1C): CCSR bit 2 on,
  PLL1 DP_CTL, DP_OP, DP_MFD and DP_MFN written, restart, wait for the lock
  without a limit, CCSR bit 2 off. No divider, bus or L2 register.
- Compared with this by an auditor: the same order up and down, the same pin,
  and the kernel's default governor is `ondemand`, so it too runs low when idle.
  The 100 us wait is nominal; at 200 MHz the kernel's loop really takes about
  266 us, so here it is 300 us.
- 200 MHz by a divider of the 532 MHz isn't something this kernel does, so it
  is not known to be safe at 0.85 V.

## Sound by the SDMA
Off by default: `-DPCM_YPR0N_SDMA`. Otherwise the CPU fills the FIFO of SSI2 from
its interrupt, some 21,800 times per second. With it the SDMA does, and there is
one interrupt per buffer: 43 per second, as the mixer's blocks are then 1024
frames, the size of the hosted version. **Not tried on a player yet.** It was
written along with the interrupt, which was the safer start, and stayed off.

What Samsung's kernel does, and `pcm-ypr0n.c` too:

| What | Value | Kernel |
|---|---|---|
| Access to SSI2 for CPU and SDMA | SPBA + 0x14 = 5 | 0xC000BE3C-0xC000BE44 |
| Context switching | dynamic, CONFIG = 3 | `iapi_Init` 0xC003327C |
| Channel, priority, request | 31, 2, 25 | table entry at 0xC022E2D8 |
| Script | 961 of the ROM, memory to the shared bus | `mxc_sdma_get_script_info` 0xC00269EC |
| Bytes per request | 4 | same entry |
| FIFO asks when | 4 words are free (SFCSR 0x00640064) | `imx_ssi_startup` 0xC0183000 |
| Waiting descriptors | two periods at the start, one more after each | `imx_pcm_trigger` 0xC018217C, `audio_dma_irq` 0xC01822DC |

- Rockbox has the next buffer only when this one has been read, and the FIFO lasts
  91 us. So the last 128 frames (2.9 ms, at most half) of each buffer are copied, and the
  interrupt comes when the rest has been read: it may be that late. That is also
  enough for `YPR0N_CPUFREQ`, which has interrupts off for 0.1 ms.
- The buffer is cleaned from the caches first. The descriptors and copies are not
  cached.
- It goes back to the interrupt, until the next start, when: the SDMA can't be set
  up, its descriptor has an error, a buffer isn't read 50 ms after it should have
  been, or the FIFO ran dry three times. The log says "sound: no DMA any more" and why.
- After a crash nobody gives it a next buffer: it stops after what it has, within
  50 ms with the mixer's blocks, and the watchdog's or MBoot's reset ends it.
- With other options: the card's SDMA channel is 30 with priority 1, so the sound
  goes first. Both are set up with interrupts off, as the sound card's sound starts
  from the USB interrupt. SDMA and SPBA keep their clock gates. With `YPR0N_BUS_LOW` the SDMA
  has a 25 MHz bus, as in LightROM while it plays with the screen off.

## Sleep in Rockbox
Off by default: Settings, General Settings, System, "Sleep Instead of Power
Off". Then holding Power sleeps, a tap on Power wakes, and System gets a Power
Off item. The shared part is `sleep_player()` in `apps/misc.c`, the same as in
the hosted version. Idle power off, the sleep timer and a low battery still
switch the player off.
- Levels, `sleep mode` in config.cfg: `doze` (level 1), `wait` (2) and `stop`
  (3, deep sleep). They are `imx37_sleep()`'s levels. Level 3 passed its test
  on the player once the L2 cache was switched off properly (sleep-fix), but
  only a build with `-DYPR0N_DEEPSLEEP` has it, and there it is the default.
  In any other build `sleep mode: stop` means `doze`, which is the default.
- Switching off with the setting on: hold Power and Back together for as long
  as Power alone takes to sleep (about 2 seconds). It is the normal clean
  switch-off of the System menu (`sys_power_off_button()` calls
  `sys_poweroff()`: settings and position saved, card finished) and it wins
  over a sleep, in whichever order the buttons went down: button.c counts from
  the last change of the buttons. With the setting off Power alone already
  switches off, so nothing changes. With the cable in nothing happens, as for
  Power alone. If Power is still down when `power_off()` gets to the power chip
  it waits for the release, at most 3 seconds. Where Back quits on its own key
  press (some plugins) the plugin ends first and the switch-off goes on.
- If level 2 or 3 is refused or fails, it sleeps at level 1 and logs why.
- After 2 days asleep, counted by the SRTC, the player switches off. A round in
  which the SRTC makes an impossible jump counts as the time its alarm was set
  for. If the alarm never comes in level 3, the watchdog restarts the player
  within 128 s.
- Playback stops before the sleep and doesn't start by itself afterwards:
  "Resume Playback" goes on at the same place.
- The log says "really slept" only if the clocks prove it: in level 3 the GPT
  must stand still while the SRTC runs, for at least 5 seconds.
- Order: radio and playback stop, settings saved, button released (at most
  15 s, else refused), card, sound and screen off, sleep. Back in reverse.
- The hardware watchdog keeps running. The CPU wakes about every minute to feed
  it, and at least every 10 minutes to measure the battery with the screen
  off. A low battery (3.47 V) switches off. If the power chip doesn't answer
  in three tries the player wakes up, and the check above takes over.
- After waking the card is asked for its status at its old address. The same
  card goes on as it was; another or no card is announced as removed and
  inserted, so nothing old is used.
- A refusal (external power, a held button, a power chip that doesn't answer,
  a clock alarm that doesn't work, another memory setup) says so and Rockbox
  carries on.
- A plugin is asked to quit first. One that ignores this is made to a second
  later, when it next asks for a button: `apps/plugin.c` then runs its
  `atexit()` function, stops its sound and returns to Rockbox, as
  `exit_on_usb()` in a plugin does. Only a plugin that never asks for a button,
  or that has a thread, timer or event callback but no `atexit()` function,
  can't sleep: after about 10 seconds the player switches off normally.
- On a card that Rockbox may not write to a plugin still runs, but doesn't keep
  scores, settings or games. The first time it tries, Rockbox says so.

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
| I2C1 (radio) | 0xE3FC8000 | CCGR1.CG14 | 0 | `bus_init()`, `transfer()`, off again after each. Only in Rockbox, not in the test program |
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
| USB OTG, only with `-DYPR0N_USB` | 0xC3FD4000 | CCGR0.CG6 (PHY), CCGR2.CG11, CCGR1.CG0, CCGR2.CG12 (first 0.1 s) | 0, 0, 1, 0 | `core_on()` in `usb-ypr0n.c` |
| ESDCTL, only read, sleep level 3 | 0xE3FD9000 | none | - | - |
| SRTC, sleep | 0xC3FA4000 | CCGR4.CG13 | 3 | `imx37_sleep()` |

"None" means that the kernel uses the block without a clock of that name, not
that somebody has tried it with every gate off. The bus clocks behind it
(CCGR0.CG0-2, CG12-14, CCGR5.CG12-14) are never switched fully off by Linux and
not touched here. Not used at all: UART, SSI1, CSPI1/2, EPIT, PWM, KPP,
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

## Radio
Si4709 at 0x10 on I2C1, driven by Rockbox's own `si4700.c` and `rds.c` with the
settings of the hosted build. Its sound goes into line input 1 of the AS3543 and
through the codec's mixer to the headphones; no samples are involved.

| Pin | Use | Evidence |
|---|---|---|
| GPIO2_19, pad AUD5_RXC (mux 0x120 = 4, control 0x380 = 5) | reset: low = off, high = on | si4709.ko 0x2C4 `si4709_power_on` and 0x238 `si4709_power_off`: pin number 0x33454118, ALT4, 5, output, 100 ms. Hosted `radio-ypr.c`: same pin, levels, control and time, but ALT3 instead of ALT4. ALT4 is GPIO, also in the kernel's pin number |
| GPIO2_12, 13 | I2C1 | see above. As GPIO (ALT4) only to free a stuck bus, as MBoot does |
| GPIO1_4 | the chip's interrupt | si4709.ko 0x368 only prints a line for it. Not touched: RDS is polled every 40 ms as in the hosted build |

Neither source switches a supply or a clock for the chip, nor does this driver.

Rules:
- The chip is held in reset except while the radio is in use, and during the
  0.4 s at start in which `si4700_init()` looks for it (with `-DYPR0N_FAST_START` in a thread, while
  the main thread reads the card). `audio_ypr0n_close()`
  puts it back, so that covers power off and sleep. Panics, exceptions, restarts
  and the lost battery measurement do it with `gpio_radio_off()`.
- Every transfer has the time limits of `i2c-imx37.c`. After an error the bus is
  freed and the transfer repeated once. If that fails too, the radio is switched
  off and logged, and everything reads as 0. If it happens at the start, there
  is no radio in the menu.
- Before the chip is switched on or off, also after an I2C error, the line input is
  muted (`audio_ypr0n_line_mute()`), against a click.
- Sleep stops the radio first (`radio_stop()`). After waking, pins and bus are
  set up again (`radio_ypr0n_resume()`) and the radio is off.
- The cable detector at 0x25 on the same bus is never addressed.

Values of the power chip that only the radio needs, all in `pmu-list.c`. They are
exactly what the hosted build writes (`as3514.c`, `audiohw_set_monitor()` and
`as3514_set_volume()`):

| Register | Values | Meaning |
|---|---|---|
| 0x0A | 0x20-0x3B, also with bit 7 | line in 1 right: unmuted, -40.5 to 0 dB |
| 0x0B | 0x00-0x1F, 0x20-0x3B | the same left; muted, and unmuted |
| 0x14 | 0x44, 0x64 | DAC as before, and line in 1 on |

Recording (radio, microphone) is left out. It would need the codec's ADC, the
receiving side of SSI2 with its own SDMA channel, and card writes.

## Writing to the card
Only if the file `/.rocknative/allow-writes` is there at the start. Otherwise no
write command is sent. A PC has the same condition, but then the whole card, see
"USB". The test program can't write, nor can a build with
`-DYPR0N_SD_READONLY`.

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

The check stops after 20 s: then nothing is written, and the screen says so.
It takes 2.7 s for a card of 64 GB in the emulator with `-DYPR0N_FAST_START`. 1.9 s of that is
reading both FATs, 15 MB. They have to be compared, so only a faster clock for
the card would shorten it much. The first FAT stays in RAM until the check is
over, to follow the chains without the card. If there is no room for it (four
bytes per cluster) the chains are read again, with the same result.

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

Before sleep, power off and restart (`sdguard_pause()`, `sdguard_finish()`):
- Sleep: what waits is saved, and nobody may have a file open for writing. If
  that takes more than 5 s the player doesn't sleep and says so. Then no write
  starts until it is awake again. A battery that gets low asleep finds
  everything saved.
- Awake again, before the first write: the card must answer at its old address
  in the old state (it lost neither power nor contact), its CID must be the one
  the guard checked, and the partition table, boot sector, FSInfo, and all FAT
  and first folder sectors with our own clusters must have the same checksum as
  before. Otherwise writing is off until the next start.
- Power off: the same as for sleep, but without a refusal. A forced power off or
  a restart waits at most 5 s for the sector being written.
- The restart when the battery can't be measured comes from the timer interrupt:
  what waits is saved 3 s before, a write that is under way gets up to 5 s more.
- Panic, exceptions and a restart from an interrupt can't wait. They leave what
  a power cut leaves.

The database is built and saved like the rest. A power cut while files are
looked for costs nothing, the next start goes on. One while they are added to it
(`dirty` in `database_idx.tcd`) leaves half changed files: the next start builds
it again, also without being asked. Ratings and play counts in it are then gone.
After two builds that were cut off (`database_tries.tcd` has a byte for each) it
says so once and leaves it to the user. A press leaves the screen that counts the
files, also at the start. The build then goes on in the background.

## Speed of the card
Debug menu, "SD card speed": reading in pieces of 128 and 32 kB and small ones
anywhere on the card, each with the share of the CPU that nobody else could have.
Select then writes a file of 8 MB in `/.rocknative` like any other, compares it and
removes it. The results are in the RAM log too.

Four options, all off, for `make EXTRA_DEFINES="-D... -D..."`. The first three are
for reading only; writing always goes at 25 MHz or less, by the CPU.

| Option | What | Falls back when |
|---|---|---|
| `YPR0N_SD_IRQ` | sleeps until the card has the first block, instead of looking all the time | never |
| `YPR0N_SD_DMA` | the SDMA moves 8 blocks or more, the CPU sleeps; includes the first | wrong data in the check, a request that isn't served, a descriptor that isn't done |
| `YPR0N_SD_HIGH_SPEED` | up to 50 MHz (47.5 after Linux) | the card says it can't, wrong data in the check, any CRC error or time-out at that speed |
| `YPR0N_SD_WRITE_POLL` | asks every 0.1 ms, not every tick, if a write is stored, for the first 10 to 20 ms | - |

What falls back stays off until the next start of Rockbox, and the read that failed
is done again. Each time a card is started `esdhc_check_card()` reads 128 kB at
25 MHz by the CPU, then by DMA, then faster, both in 8 commands of 8 blocks and one
of 256, partly to odd addresses. It compares the CRC-32 of each block and the bytes
around the buffer. No two blocks may be equal, or swapped ones would not be seen:
it takes the start of the FAT, else of the files, else one of five places further on.
If all of those have equal blocks (an empty card) there is no DMA.

**Why they stay off.** Tested in the emulator (card cub, an emulated card that fails
every 4th read, `SDEVERY=4`, builds of pkg3 with one option each, 58 s):

| Build | Menu reached after | Result |
|---|---|---|
| pkg3 with CPUFREQ, no SD option | 11.1 s | ok |
| `YPR0N_SD_IRQ` | 11.8 s | ok |
| `YPR0N_SD_WRITE_POLL` | 11.1 s | ok |
| `YPR0N_SD_HIGH_SPEED` | 21.3 s | "writing off: the check took too long" |
| `YPR0N_SD_DMA` | never | "No partition found"; the log repeats `sd: cmd18 .. n256 error -2` |
| all four | never | the same as DMA |

With DMA the check read of 256 blocks fails again each time, and the card is not
started at all, instead of falling back to reading by the CPU. Until that is
understood on a real card, DMA and HIGH_SPEED are not in a package. They also gain
nothing for USB: with the emulated PC (63 kB writes of 2 MB, the card busy for
0.7, 3, 10, 12 or 25 ms per write command) every option and all four together give
the same speed as no option (5671, 4662, 3066, 2790, 1757 KB/s), and 7975 KB/s
for reads. The time is the card's. `YPR0N_SD_WRITE_POLL` was only a guess that the
wait for a write was lost to the tick; the emulator does not tell, and the USB log
line below is there to show what a real card does.

## USB session log line

Every build with `YPR0N_USB` counts what a USB session does and writes two lines
to the RAM log when the cable is pulled (`usb 1631 ms: wr ...` and `usb: rd ...`).
They go to `last-log.txt` the way the rest of the log does; nothing is written to
the card for them, and nothing during the session. The counters are plain
integers, changed in the USB thread. Time is `usec_timer()`.

* `wr N cmds K kB`: calls to the card for writing (up to 64 kB each), and the kB
  in them.
* `card busy`: from the last data word of a write command until the card is ready
  (the end of the data, the stop command, and the status asks): total ms, longest,
  and how many took under 1, 1 to 10, 10 to 30, over 30 ms. This is the card
  programming what it was given.
* `card data`: the rest of the time inside the write calls: commands, the CPU
  moving the data, the guard.
* `pc data`: time the driver had nothing to do while a write waited for data.
* `not on 64 kB`, `under 16 kB`: calls whose first sector is not a multiple of
  128, and calls of fewer than 32 sectors.
* `rd`: the same for reads: calls, kB, ms in the calls to the card, ms the driver
  waited for the PC to take the data, and the two counts.
* `other waits`: time between commands. `in the driver`: all time inside the
  driver's handler, the calls to the card included.

In one session: the time of the session is `pc data` + `pc takes` + `other waits` +
`in the driver`, and `in the driver` holds the write calls (`card busy` + `card
data`) and the read calls.

After a session in which the PC wrote and read 1 MB or more together, the two
lines are also appended to `/.rocknative/usb-speed.txt`, by `usb_card_back()` once
the card is mounted again and `sdguard_on()` says the check after the PC was good
(it waits for the check). Nothing is written if writing is off, the card was
pulled or changed, or the session moved less. The file starts again when it is
over 16 kB.

DMA only goes to variables and to what is above the image (audio, codec and plugin
buffer), other buffers are filled by the CPU.

- Clock: Samsung's driver may go to 52 MHz (platform data 0xC022EA58) and puts the
  card in high speed mode (CMD6), but the clock before the controller is 18 MHz,
  so nobody ran the slot faster before `stage_sd()` did, 8 MB at 47.5 MHz. The
  pads are Samsung's and the same for every speed.
- A write lowers the clock to 25 MHz first and it stays there until 2 s after the
  last one, so what is read back is read slowly. The card stays in high speed mode:
  under Linux it is written to like that too.
- DMA as in Samsung's kernel: script 892 of the ROM, request 20, 512 bytes each
  (0xC022DF4C), WML 128 words (0xC0156538), 32 kB in a descriptor, and in IRQSTATEN
  the bits 0x38 off meanwhile (0xC0155388). The controller's own DMA is not used.
- New accesses: SDMA registers 0xC3FB4000 (mapped only then), SPBA 0xC003C004 = 5
  if it isn't (BSP, `spba_take_ownership(SPBA_SDHC1)`), IRQSIGEN of eSDHC1 and
  interrupt 1.
- After an error the channel is stopped and 1 ms waited before the buffer is given
  back: a script that runs ends its 512 bytes.
- Not done on purpose: DMA for writing, ACMD23 (what isn't written yet would be
  undefined after a power cut), a watermark below a block (an early "ready" would be
  wrong data without a CRC error).

## USB
**Not tried on a player yet**, only in an emulator with a simulated PC. Off unless built with
`make EXTRA_DEFINES=-DYPR0N_USB`. Without that define nothing of it is in the
image. The card is then a drive for a PC; keyboard, sound, serial and setting the
clock from the PC are left out.

What happens:
1. The cable (GPIO1_26, 0.15 s without a change). Then chip 0x25 is asked for its
   register 0x0A, nothing else, and nothing is written to it: 0x40 is a charger,
   and that is all. 0x04 is a PC. Anything else after 2 s: it is tried, and given
   up if no PC resets the bus in 10 s.
2. Clocks and PHY (`usb-ypr0n.c`), in the order recorded from Samsung's kernel.
   Music plays on until the PC wants the drive.
3. Rockbox saves what waits, closes its files and lets go of the card
   (`sdguard_lend()`). Only then the PC gets its first answer.
   In a plugin: one that knows about USB cleans up and shows the USB screen
   itself, with its memory still taken, so `usb_storage.c` has its own 128 kB.
   One that doesn't is ended after a second (`apps/plugin.c`), then Rockbox does.
   If the PC wrote anything, step 5 needs memory too: in a plugin that holds all
   of it Rockbox then can't save until a restart.
4. The PC may write if Rockbox itself may: `/.rocknative/allow-writes` is there
   and the card was good at the start. Otherwise the drive is write protected.
   What the PC writes isn't looked at, it is the whole card.
5. When the PC ejects it, or the cable goes: the card is mounted again. If the PC
   wrote anything it is checked as at the start (`sdguard_take_back()`), and if
   it isn't good Rockbox saves nothing any more and says why. A cable pulled
   without ejecting often leaves the "not removed safely" flag.

Whatever goes wrong ends in `usb_drv_failed()`: as if the cable was pulled, until
it is plugged in again. All waits have a limit. The port's test modes, host mode
and port power aren't there: a request for a test mode is refused.

Written outside the USB block, and put back: PLL3 control 0xE3F88000 bit 5 and the
four clock gates above. CCGR2.CG12 runs from PLL3.
- Started from Linux PLL3 is off. It is on for the first 0.1 s, as in Samsung's
  kernel, which also does that around each access to the card. Nothing can be
  running from a PLL that is off, so its going off again takes nothing away. The
  card can't be hit: `esdhc_clock_init()` chose PLL2 because PLL3 was off.
- Started without Linux it is on, for the card and the screen's SPI. Then it is
  not written at all.

Not put back: CSCMR1 bit 26, the source of the PHY's clock. MBoot leaves it at 1,
PLL3. Samsung's kernel clears it once at its start (0xC000BAA4, by 0xC00254D8), for
the 24 MHz crystal, after closing the gates (0xC000B8D8, 0xC000B8F4).
`phy_to_crystal()` does the same when the first PC is plugged in: with interrupts
off CCGR0.CG6, CCGR2.CG11 and CG12 to 0, the bit to 0, the gates back as they were.
Every step is read back, and if one is wrong USB stays off. Started from Linux the
bit is 0 already and nothing of this is written. In the kernel only
`usb_phy_clk` (0xC022B7F4) uses the bit.

`-DYPR0N_USB_READONLY` besides `-DYPR0N_USB`: the PC gets a write protected drive
whatever is on the card, and `sd-guard.c` refuses its writes too, while Rockbox
itself still saves. For the first time on a player.

`/.rocknative/usb-clocks.txt`: CSCMR1, CDCDR, PLL3 and CCGR0-2 as they were when
Rockbox started, once for each different set. The start menu ran before that and
may have changed CSCMR1 bits 2 and 18 (`cold_clocks()`).

The first thing to run on a player is a test program (`--type=b`) made with
`make EXTRA_DEFINES="-DBOOTLOADER -ffunction-sections -fdata-sections -DYPR0N_USB_PROBE"`
(the first three are in its Makefile already, and this replaces them): clocks on, registers +0x000, +0x124 and +0x600 to +0x60C into the
log, clocks off. It writes nothing to the USB block, but CSCMR1 bit 26 is cleared
if it was 1. PLL3 is part of it: without it
CCGR2.CG12 would have no clock, and an access could hang.

Lists for the core are in uncached RAM and it gets physical addresses; the data
buffer is used through the uncached map only.

## Compared with Rockbox under Linux
The codecs, menus, keys and settings are the same (`settings_list.c` of both
builds compared), except for the following.

| | Without Linux | Why |
|---|---|---|
| Recording, also from the radio | none, with its 24 settings and 4 encoders | needs the codec's ADC, a second SDMA channel and values for the power chip |
| Wake-up alarm | none | needs registers of the power chip that aren't on the list |
| Database | the same if writing is allowed, else it can be used but not built | see "Writing to the card". `utils/ypr0tools/hosted2native.py` takes the one of the hosted build over |
| Music in the internal memory | not there | rule 1 |
| USB | none, unless built with `-DYPR0N_USB` | see "USB" |
| Card | seen as `/`, hosted as `/mnt/mmc` | playlists of the hosted build are understood, the settings go through the same tool |
| CPU | always 532 MHz, and it only stops when idle with `-DYPR0N_IDLE_WFI_SAFE` (L1 caches off meanwhile, as Linux on the i.MX31 and 35; without that it hung) | rule 3. Under Linux 200 or 532 MHz, and it never stops (`mxc_jtag_enabled`) |
| Directory cache, database in RAM | there | hosted Linux has its own cache |

## Game Boy emulators
gpSP and Rockboy draw straight into the picture that the IPU sends:
`rb->lcd_get_scanout()` gives its address (`FRAME`, 24 bit, not cached). It
returns NULL when the screen is off or gets its pixels over SPI; then they draw
in Rockbox's framebuffer and call `lcd_update()`, as Rockboy also does for a
rotated picture or with its statistics on. The framebuffer doesn't have the
game's picture in it, only what is around it. No register of the IPU is touched,
so nothing has to be put back at the end.

New code from gpSP's translator is only cleaned from L1 (`gpsp_cache_sync()`):
L2 is behind both L1 caches, so it can stay; Samsung's kernel does the same in
`v6_coherent_kern_range`. The IPU could fetch RGB565 itself,
but that would only save about 3 % of the time of a frame.

## The offline map (`aarhusmap.rock`)
Its source is in its own repository, not here; `env/build-native.sh` there builds
it against this tree. The plugin goes in `/.rocknative/rocks/apps`, the map files
in `/aarhusmap` on the card, the same folder that the Linux version uses. Its
last position is kept in `/.rocknative/aarhusmap.cfg` if writing is allowed.
Its screens run in a thread with 64 kB of stack, because the search needs about
12 kB and the main thread has 8.

Finding the place by FM stations doesn't work yet: the plugin API has no tuner
functions, and a plugin may not use the bus itself (see "Radio"). It would need:
- open: fails if the radio is on or paused, or there is no chip. It powers the
  chip up muted (`RADIO_SLEEP` 0, `RADIO_MUTE` 1, `RADIO_REGION`), leaves the
  audio source alone so that music goes on, and keeps the radio screen out.
- measure one frequency: tune, wait for the end of tuning (about 60 ms, with a
  time limit) and give the RSSI. `RADIO_RSSI` as it is now can't be used: with
  the backlight off `si4700_get()` returns the maximum without measuring.
- close: chip off again. Also done by Rockbox itself at sleep, power off, USB
  and when the plugin ends or the owner turns on the radio.
All of them wait 60 to 210 ms, so the map calls them from a thread.

## Black box (`-DYPR0N_DEBUG`)
For freezes: the player records what it does in RAM that a reset leaves alone,
and the next start writes it as text to `/.rocknative/debug/NNN.txt` (the newest
20 are kept). Without the option nothing of it is in the binary.

| RAM | What |
|---|---|
| 0x40420000 | values of the switches |
| 0x40421000 | the newest state: last tick, interrupt, thread, who switched interrupts off, all threads (once a second) |
| 0x40430000 | 4 banks of 256 kB, one for each session |
| 0x40540000 | a copy of code and constants, for the memory check |

A bank has a layout number; one of a build with another layout is kept and named in
the RAM log, not read. When there is no place left, the oldest of those goes. A damaged header gives a line there too.

The clock (GPTCNT) is back at 0 after 71 minutes. So the report compares no times:
it goes back from the newest event, and each list gets a mark every 30 minutes. The
length of a session is counted in ticks. Asleep there are none, so after a sleep
each list gets a mark with how long it was. `ypr0n/test/box/run.sh` tests that with the
real code, for sessions from 3 s to three days.

A bank that isn't saved is never used again; when all four are taken the session
isn't recorded, and the RAM log says so. An event is 16 bytes, written uncached in
one burst, and the write buffer is drained *before* what may hang. So a read that
stops the bus is still there as "about to". Four lists, so that what comes often
can't push out the rest: thread switches, interrupts and clock gates (at most 40
in a tick); SD commands; SD data blocks (64); all other things.

What a hang can hide: an access to a register that isn't recorded shows as the last
step before it. "NOT DONE" at a data block means its words, or the look after them:
the end is recorded after that look, so that it doesn't lengthen the time between
the last word and the look, where a "ready" that is too old would show.

After 8 s without the main thread the screen shows the threads. That needs the
tick; if interrupts are dead only the RAM tells. A summary of the last events is
also at the end of the RAM log, made by a thread (the sound can wait only 90 us, so not in the
tick, unless that thread stands still) and some 2 s old at most, so that LightROM's side and
`last-log.txt` have it without any change there.

How a session ended is marked in its bank, only after a clean switch-off, restart
or save. The reset reason isn't used for that: after a watchdog or software reset the
real player goes OFF, because MBoot wants the Power button, and the next start then
says "switched on" (0x10).

So after a freeze: wait until the player is off, press Power shortly (not long) and
soon. The RAM was still good after 18 and 35 s; longer isn't measured. What starts
then, the normal Rockbox with `-DYPR0N_BOX_SAVER` or the debug build, saves the report.
Pieces that the RAM lost are left out, by their checksums; with a damaged header the
whole box is lost.

`/.rocknative/debug/debug.txt` has the switches, lines of `name = on` or `name = off`:

| Switch | Default | |
|---|---|---|
| `charge 350 mA` | off | on: 350 mA. Off: 55 mA |
| `idle stops cpu` | off | on: WFI when idle, with the L1 caches off, not with a cable in (`imx37_idle()`). **It can freeze the player**, to test only |
| `idle stops cpu l1 on` | off | the same as a build did that **froze the player**, for comparing the two |
| `usb audio` | off | on: the setting counts. Off: always the drive |
| `deep sleep` | as built | on: level 3. Off: level 1 |
| `memory check` | on | code, constants, free RAM and stacks, a round in some seconds |
| `fast events` | on | thread switches, interrupts, clock gates |
| `cpu saves power` | off | only in a build with `-DYPR0N_CPUFREQ`. On: 200 MHz at 0.85 V when there is little to do. Off: always 532 MHz at 1.05 V. Works at the next change of speed |
| `usb console` | on | with a PC it is a serial port, see below. Off: the PC gets the card |
| `sd detail` | on | steps of a card command, data blocks. Off: only begin and end of a command, nothing between the data words |

A line that isn't understood makes the whole file invalid: then the defaults. None
of them switches a protection off.

Of the two `idle` switches and `cpu saves power` only one is ever on, the last one: a
CPU that hangs in the wait is reset at the voltage that it has, so that must be the
high one. The wait also looks at the clock and the voltage itself. After a session
that hung with an `idle` switch on both are off again at the next start, also in the
file, and the start screen tells. That needs the RAM: not after 15 s of Power or an
empty battery. These three and `usb console` can't be changed by the USB console; in
the menu they ask for Select on the player itself.

The normal Rockbox uses that RAM for music, so it would erase what a freeze left.
Built with `-DYPR0N_BOX_SAVER` it records nothing, but keeps its hands off
0x40420000-0x40530000 (1.1 MB less buffer) and saves a black box at its start (so only
of freezes in the debug build; of its own there is `last-log.txt`, as before),
after the check of the card. As the debug build: one at each start, in 20 s at most
with the reading back, the newest first. If that fails the box stays in
RAM, and the next try writes less.

### What the debug build may write

As its buttons can come from a PC, the guard (`sd-guard-check.c`) lets it change two
folders only: `/.rocknative/debug-rockbox` and `/.rocknative/debug`. All else on the
card is refused, by sector: music, `/Playlists`, the normal Rockbox and its settings.
It can't make those two folders either: without `debug` on the card nothing is saved
and a black box stays in RAM. With the switch `usb console` off a PC gets the whole
card as a drive, as in the normal build.

### Start screen and self test

The debug build starts with a menu that says DEBUG: normal use, self test, the last
black box, switches. 60 s after the
last press it goes on to normal use. Without any press since the start the player
switches off by then, as the normal build does. The self test runs until a button is pressed: it reads the whole
card in pieces, each twice, and compares; writes and removes a file in
`/.rocknative/debug/test` (64 MB in all at most), saves settings (500 times at most),
plays up to 10 tracks at -50 dB, switches the light, draws, waits. The order is random
from a seed that is in the RAM log, with a line for each round. It stops below 20%
battery, 10% with a cable, and when a PC gets the card. It doesn't sleep, restart or
change charging or voltage.

A "Debug" item in the start menu in flash would have to: look at 0x40430000 on for the
banks *before* anything uses that RAM (`box_place()`, `box_unsaved()`); show how the
last session ended, with `box_report()`; save it if the card is writable; and start the
debug build with the RAM untouched up to 0x40700000. Not built.

### USB console

With the switch `usb console` on the debug build is a serial port (CDC-ACM, product
0x5126) and Rockbox keeps the card. `ypr0n/pc/console.py` on Windows needs no driver
and no Python package: start it, start the player, then put the cable in. With the
cable in at the start the player goes to LightROM. It writes all with the PC's time to
a file: the RAM log, the events (without `fast`), and each second where the threads
are, the battery and how often the sound ran dry.

Commands, a fixed list: `info`, `status`, `threads`, `screen` (a picture on the PC),
`key NAME [MS]` (as from the button driver, 3 s at most, Power 1 s, with a
pause after each), `switch [NAME = on]`
(writes `debug.txt`, the only write), `live on|off|fast`.

After a hang the PC has what came until some 10 ms before it, not the step that hangs:
that is in the RAM, for the next start. Sleep can be asked for but is refused with a
cable in; that, the start and charging without a PC can't be tested this way. The
traffic itself changes the timing a little.

### Slots of LightROM's test menu

`native-6` (`boot/ypr0n-rockbox.r0n`) asks the loader for stage 6 and an image with
`IMAGE_KIND_ROCKBOX`, `native-7` (`boot/ypr0n-menu.r0n`) for stage 1 and
`IMAGE_KIND_TEST`. Size limit, address, watchdog and checks are the same, and Rockbox
doesn't look at the stage. With `-DYPR0N_TEST_SLOT` an image has the kind for
`native-7`. The guard in flash refuses that kind, so it can't become the normal Rockbox.
