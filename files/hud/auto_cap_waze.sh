#!/bin/sh
# USB-only /dev/fb1 screenshot capture for Apple CarPlay (CMU150).
# Captures the active 800x480 UYVY422 page (768,000 bytes) directly from /dev/fb1
# — zero H.264 decoding, zero carplayd hooks, zero RAM (/tmp) storage.
#
# Convert any captured frame on Mac with:
#   ffmpeg -f rawvideo -pixel_format uyvy422 -video_size 800x480 -i frame.uyvy frame.png
#
# Safety & Multi-USB Policy (zero manual setup):
#   - Supports BOTH USB ports (scans all /tmp/mnt/<name> mounts via /proc/mounts).
#   - ALWAYS skips any drive that looks like a Mazda navigation SD card
#     (contains NNG/, nng/, content/map/, or both license/ and content/).
#   - No manual marker file required — works automatically with any non-nav USB drive.
#   - If a drive is mounted read-only (ro), automatically runs
#     `mount -o remount,rw <mnt>` once and verifies write access.
#   - If 2 USB drives are connected and the first becomes full/read-only/unwritable,
#     automatically switches to the second drive.
#   - If NO eligible USB drive with >= MIN_FREE_KB is available, does NOTHING.
#
# Usage:
#   sh auto_cap_waze.sh [interval_sec] [max_frames]            # one-shot (0 = unlimited)
#   sh auto_cap_waze.sh --watch [interval_sec] [max_frames]    # boot daemon mode
#   Defaults: interval_sec=10, max_frames=0 (unlimited until < 200 MB free)
#
# Optional early stop (for current session on active drive):
#   touch /tmp/stop_cap

WATCH_MODE=0
if [ "$1" = "--watch" ]; then
    WATCH_MODE=1
    shift
fi

INTERVAL="${1:-10}"
MAX_FRAMES="${2:-0}"   # 0 = unlimited (guarded by MIN_FREE_KB)
FB_DEV="/dev/fb1"
PAN_FILE="/sys/class/graphics/fb1/pan"
STOP_FILE="/tmp/stop_cap"
PAGE_BYTES=768000      # 800 * 480 * 2 (UYVY422)
MIN_FREE_KB=204800     # 200 MB safety margin
WATCH_POLL_S=10

is_nav_sd() {
    mnt="$1"
    [ -d "$mnt/NNG" ] || [ -d "$mnt/nng" ] || [ -d "$mnt/content/map" ] && return 0
    [ -d "$mnt/license" ] && [ -d "$mnt/content" ] && return 0
    return 1
}

is_mounted() {
    awk -v m="$1" '$2 == m { found=1 } END { exit !found }' /proc/mounts 2>/dev/null
}

in_list() {
    target="$1"
    list="$2"
    for item in $list; do
        [ "$item" = "$target" ] && return 0
    done
    return 1
}

check_free_kb() {
    dir="$1"
    # BusyBox df -k can wrap long device names across 2 lines; the last 3 tokens
    # are always: <Available_KB> <Use%> <Mounted_on>.
    free_kb=$(df -k "$dir" 2>/dev/null | tr '\n' ' ' | awk '{print $(NF-2)}')
    case "$free_kb" in
        ''|*[!0-9]*) echo "0" ;;
        *) echo "$free_kb" ;;
    esac
}

ensure_writable() {
    mnt="$1"
    test_file="$mnt/.waze_cap_rw_test"
    if ( : > "$test_file" ) 2>/dev/null; then
        rm -f "$test_file"
        return 0
    fi
    # Only called after non-nav SD card check passes: try remounting rw once.
    mount -o remount,rw "$mnt" 2>/dev/null || return 1
    if ( : > "$test_file" ) 2>/dev/null; then
        rm -f "$test_file"
        return 0
    fi
    return 1
}

find_usb_mount() {
    skip_list="$1"
    candidates=$(awk '$1 ~ /^\/dev\/sd/ && $2 ~ /^\/tmp\/mnt\/[a-zA-Z0-9_]+$/ { print $2 }' /proc/mounts 2>/dev/null)
    for mnt in $candidates; do
        [ -d "$mnt" ] || continue
        in_list "$mnt" "$skip_list" && continue
        is_nav_sd "$mnt" && continue

        free_kb=$(check_free_kb "$mnt")
        [ "$free_kb" -lt "$MIN_FREE_KB" ] && continue

        ensure_writable "$mnt" || continue
        echo "$mnt"
        return 0
    done
    return 1
}

get_active_page() {
    # /sys/class/graphics/fb1/pan outputs "0,0", "0,480", or "0,960"
    yoff=$(cut -d',' -f2 "$PAN_FILE" 2>/dev/null | tr -d ' \r\n')
    case "$yoff" in
        480) echo "1" ;;
        960) echo "2" ;;
        *)   echo "0" ;;
    esac
}

# Return codes:
#   0 = session completed (max_frames reached or /tmp/stop_cap)
#   2 = drive became unavailable/full/unwritable (caller should try another drive)
capture_session() {
    usb_mnt="$1"
    out_dir="$usb_mnt/waze_caps"
    mkdir -p "$out_dir" 2>/dev/null || return 2

    free_kb=$(check_free_kb "$out_dir")
    if [ "$free_kb" -lt "$MIN_FREE_KB" ]; then
        return 2
    fi

    [ -r "$FB_DEV" ] || return 2
    rm -f "$STOP_FILE"
    echo "fb1_cap start: usb=${usb_mnt} interval=${INTERVAL}s max_frames=${MAX_FRAMES} free=${free_kb}KB" >> "$out_dir/index.log"

    i=1
    while [ "$MAX_FRAMES" -eq 0 ] || [ "$i" -le "$MAX_FRAMES" ]; do
        if [ -f "$STOP_FILE" ]; then
            echo "stop file detected, exiting session" >> "$out_dir/index.log"
            rm -f "$STOP_FILE"
            return 0
        fi

        if ! is_mounted "$usb_mnt" || is_nav_sd "$usb_mnt"; then
            return 2
        fi
        free_kb=$(check_free_kb "$out_dir")
        if [ "$free_kb" -lt "$MIN_FREE_KB" ]; then
            echo "low USB free space (${free_kb}KB < ${MIN_FREE_KB}KB), switching/stopping" >> "$out_dir/index.log"
            return 2
        fi

        page=$(get_active_page)
        num=$(printf "%05d" "$i")
        uptime=$(awk '{print int($1)}' /proc/uptime 2>/dev/null || echo "0")
        dest="$out_dir/fb1_up${uptime}s_${num}_p${page}.uyvy"

        if dd if="$FB_DEV" bs="$PAGE_BYTES" skip="$page" count=1 of="$dest" 2>/dev/null; then
            echo "fb1_${num}: page=${page} free=${free_kb}KB saved $dest" >> "$out_dir/index.log"
        else
            echo "fb1_${num}: dd failed (USB full or removed?), switching/stopping" >> "$out_dir/index.log"
            return 2
        fi

        i=$((i + 1))
        if [ "$MAX_FRAMES" -eq 0 ] || [ "$i" -le "$MAX_FRAMES" ]; then
            sleep "$INTERVAL"
        fi
    done

    echo "fb1_cap done (${MAX_FRAMES} frames)" >> "$out_dir/index.log"
    return 0
}

if [ "$WATCH_MODE" -eq 0 ]; then
    SKIP=""
    while true; do
        USB_MNT=$(find_usb_mount "$SKIP")
        [ -z "$USB_MNT" ] && exit 0
        capture_session "$USB_MNT"
        rc=$?
        [ "$rc" -eq 0 ] && exit 0
        SKIP="$SKIP $USB_MNT"
    done
fi

# --watch daemon mode:
# - Picks any eligible non-nav writable USB drive across both ports (no marker needed).
# - With MAX_FRAMES=0, captures continuously until < 200 MB free, then fails over
#   to the second USB drive automatically.
# - Clears a drive from DONE_LIST once it is unplugged so re-inserting starts fresh.
DONE_LIST=""
while true; do
    NEW_DONE=""
    for d in $DONE_LIST; do
        if is_mounted "$d"; then
            NEW_DONE="$NEW_DONE $d"
        fi
    done
    DONE_LIST="$NEW_DONE"

    USB_MNT=$(find_usb_mount "$DONE_LIST")
    if [ -n "$USB_MNT" ]; then
        capture_session "$USB_MNT"
        DONE_LIST="$DONE_LIST $USB_MNT"
    else
        sleep "$WATCH_POLL_S"
    fi
done
