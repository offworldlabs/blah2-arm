#!/bin/bash
# Blocks until an SDRplay USB device (vendor 1df7, the RSPduo) is visible, then
# returns 0. The desktop compose runs it before sdrplay_apiService and blah2, so
# a node with no RSPduo plugged in waits quietly instead of crash-looping.
#
# With BLAH2_CAPTURE_TYPE=Network (macOS, where IQ arrives over the network
# from the bridge) there is no USB RSPduo to wait for: it says so and returns 0
# at once.
#
# USB_SYSFS_ROOT only exists so the script can be tried against a fake tree.
# A stop signal ends the wait with 143 (TERM) or 130 (INT), never 0, so a
# `wait-for-rspduo.sh && exec ...` chain does not start anything on shutdown.

if [ "${BLAH2_CAPTURE_TYPE:-}" = Network ]; then
    echo "BLAH2_CAPTURE_TYPE=Network: not waiting for a USB RSPduo"
    exit 0
fi

root=${USB_SYSFS_ROOT:-/sys/bus/usb/devices}
pid=

trap '[ -n "$pid" ] && kill "$pid" 2>/dev/null; exit 143' TERM
trap '[ -n "$pid" ] && kill "$pid" 2>/dev/null; exit 130' INT

present() {
    local f v
    for f in "$root"/*/idVendor; do
        [ -r "$f" ] || continue
        v=$(cat "$f" 2>/dev/null)
        [ "${v,,}" = 1df7 ] && return 0
    done
    return 1
}

present && exit 0

SECONDS=0
next=0
while ! present; do
    if [ "$SECONDS" -ge "$next" ]; then
        echo "no RSPduo found on USB (vendor 1df7), waiting"
        next=$((next + 60))
    fi
    sleep 2 &
    pid=$!
    wait "$pid"
    pid=
done
exit 0
