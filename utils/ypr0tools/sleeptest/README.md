One suspend test for the Samsung YP-R0, started by hand before Rockbox:
copy it to /tmp and run `/tmp/sleeptest /mnt/media0/sleep-test.txt standby`.

- `standby` stays close to the processor's normal idle state, try it first;
  `mem` also stops the main oscillator
- exit codes: 0 slept and woke with working storage, 2-10 refused before the
  sleep, 11 the kernel refused, 12 it returned at once, 13 the card doesn't
  work any more, 20 the internal storage doesn't work any more: start nothing,
  reset the player
- start nothing after 0 and 11-13 either: switch the player off, so that the
  flash controller gets a fresh start
- if the log ends with "next: ...", the player didn't get through the sleep
- build: `make CROSS_COMPILE=... OUT=dir` (static, needs a libc for Linux
  2.6.24 or older)
