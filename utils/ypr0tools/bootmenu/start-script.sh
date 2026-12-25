#!/bin/sh
# Start script. Normally it starts rockbox.1, and rockbox.2 if that one stops
# during startup. Hold User while starting for a menu (boot/menu.txt).
L=/mnt/media0/rockbox-start.txt
B=boot_times.txt
C=/tmp/bootchoice
choice=

now() { read a b < /proc/uptime; echo "$1, uptime $a s" >> $L; }

# returns 0 if startup was completed
run() {
    [ -f $1 ] || return 1
    chmod +x $1
    rm -f $B
    now "--- $1 starts"
    sync
    ./$1 >> $L 2>&1
    echo "--- $1 ended with code $?" >> $L
    now "---"
    # this file is written once startup is complete
    [ -f $B ] && return 0
    dmesg 2>/dev/null | tail -n 25 >> $L
    return 1
}

# menu <file> [now]: sets choice
menu() {
    choice=
    rm -f $C
    [ -f boot/bootmenu ] || return
    chmod +x boot/bootmenu
    boot/bootmenu boot/$1 $C $2 >> $L 2>&1 &
    M=$!
    # stops a menu that hangs
    ( sleep 120; kill -9 $M ) > /dev/null 2>&1 &
    W=$!
    wait $M
    R=$?
    kill $W 2>/dev/null
    [ $R = 10 ] && [ -f $C ] && read choice < $C
    now "menu code $R choice $choice"
}

# Starts a file in /tmp, because the storage goes away while it runs. No
# output to $L: a file that is open for writing blocks the read-only step.
from_tmp() {
    P=$1
    shift
    [ -f boot/$P ] && cp boot/$P /tmp/$P && chmod +x /tmp/$P || return 1
    sync
    /tmp/$P "$@"
    R=$?
    # 20: the storage doesn't answer any more, so nothing can be started
    [ $R = 20 ] && exit 1
    now "$P $* ended with code $R"
    rm -f /tmp/$P
}

# Only 2-10 mean that it didn't try to sleep. After a sleep the storage gets a
# fresh start: the script that called this one switches the player off.
sleep_test() {
    R=
    from_tmp sleeptest /mnt/media0/sleep-test.txt $1
    case "$R" in
    0|1[1-3])
        sync
        exit 0
        ;;
    esac
}

# A damaged storage can be read-only; nothing starts without a log
echo "=== start" > $L || L=/tmp/rockbox-start.txt

# The last start was a native image: save its log from RAM before anything
# else uses that memory. Doesn't start the image again. The mark goes away
# first, so that this can hang or crash only once.
if [ -f /mnt/media0/native-pending ]; then
    cp /mnt/media0/native-pending /tmp/native-pending
    rm -f /mnt/media0/native-pending
    sync
    if [ -f boot/nativelog ]; then
        chmod +x boot/nativelog
        boot/nativelog /mnt/media0/native-log.txt /tmp/native-pending >> $L 2>&1 &
        M=$!
        ( sleep 15; kill -9 $M ) > /dev/null 2>&1 &
        W=$!
        wait $M
        R=$?
        kill $W 2>/dev/null
        now "nativelog code $R"
    fi
fi

menu menu.txt
# two entries open a second menu
case "$choice" in
sleep|native)
    menu $choice.txt now
    ;;
esac

case "$choice" in
poweroff)
    # the script that called this one switches the player off
    sync
    exit 0
    ;;
sleeptest)
    sleep_test standby
    ;;
sleepfix-*)
    # the kernel module that keeps one more clock on during the sleep
    if insmod boot/sleepfix.ko >> $L 2>&1; then
        now "sleepfix is loaded"
        sleep_test ${choice#sleepfix-}
        rmmod sleepfix >> $L 2>&1
    fi
    ;;
sleep-mem)
    sleep_test mem
    ;;
native-[0-5])
    # Checksums of the card, to compare with those of stage 3
    if [ $choice = native-3 ] && [ -f boot/crc-linux ]; then
        chmod +x boot/crc-linux
        sync
        boot/crc-linux > /mnt/media0/native-card.txt 2>&1
    fi
    # Only comes back if nothing was started; then Rockbox starts below
    from_tmp nativeboot /mnt/media0/native-boot.txt boot/r0native.ko \
        boot/ypr0n-test.r0n ${choice#native-}
    ;;
native-6)
    from_tmp nativeboot /mnt/media0/native-boot.txt boot/r0native.ko \
        boot/ypr0n-rockbox.r0n 6
    ;;
report)
    if [ -f boot/memdump ]; then
        chmod +x boot/memdump
        now "hardware report starts"
        sync
        boot/memdump /mnt/media0/hardware-report.txt boot/*dumplist*.txt >> $L 2>&1
        now "hardware report code $?"
    fi
    ;;
rockbox.[0-9])
    run $choice && { sync; exit 0; }
    ;;
esac

for n in rockbox.1 rockbox.2; do
    [ $n = "$choice" ] && continue
    run $n && break
done
sync
