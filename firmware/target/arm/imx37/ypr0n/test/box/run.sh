# Builds and runs test-boxreport.c on a PC with gcc. GPL v2 or later.
set -e
cd "$(dirname "$0")"; d=$(mktemp -d); y=../..
for h in config system kernel imx37 mmu-imx37 ccm-imx37 timefuncs rbversion; do echo '#include "shim.h"' > $d/$h.h; done
# the drain and the fixed address are for the player only
sed -e 's/^    asm volatile.*$//' -e 's/((void \*)((a) + NOCACHE_BASE))/((void *)(test_ram + ((a) - 0x40420000)))/' $y/blackbox-internal.h > $d/blackbox-internal.h
sed -i "s,\"blackbox-ypr0n.h\",\"$PWD/$y/blackbox-ypr0n.h\"," $d/blackbox-internal.h
for f in list line report; do cp $y/box$f-ypr0n.c $d/; done
sed 's,"../../blackbox-internal.h","blackbox-internal.h",' test-boxreport.c > $d/test.c
gcc -O1 -g -Wall -Wno-format -fsanitize=undefined -DYPR0N_DEBUG -I$d -I. -I$y -o $d/t $d/test.c $d/box*.c
$d/t
rm -r $d
