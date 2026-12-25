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

echo "=== start" > $L

rm -f $C
if [ -f boot/bootmenu ]; then
    chmod +x boot/bootmenu
    boot/bootmenu boot/menu.txt $C >> $L 2>&1 &
    M=$!
    # stops a menu that hangs
    ( sleep 120; kill -9 $M ) > /dev/null 2>&1 &
    W=$!
    wait $M
    R=$?
    kill $W 2>/dev/null
    [ $R = 10 ] && [ -f $C ] && read choice < $C
    now "menu code $R choice $choice"
fi

case "$choice" in
poweroff)
    # the script that called this one switches the player off
    sync
    exit 0
    ;;
sleeptest)
    if [ -f boot/sleeptest ] && cp boot/sleeptest /tmp/sleeptest; then
        chmod +x /tmp/sleeptest
        sync
        /tmp/sleeptest /mnt/media0/sleep-test.txt
        R=$?
        # 20: the storage doesn't answer any more, so nothing can be started
        [ $R = 20 ] && exit 1
        now "sleep test ended with code $R"
        rm -f /tmp/sleeptest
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
