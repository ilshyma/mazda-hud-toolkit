#!/bin/sh
# probe_hud_icons.sh — Standalone Mazda HUD ECU icon ID prober
#
# Cycles through undocumented/candidate `nextManeuverInfo` glyph IDs on the
# Active Driving Display (HUD) via com.jci.vbs.navi and displays "ID=<n>" in
# the street-name strip right beside each glyph so the driver/observer can
# log which IDs render a real icon vs blank.
#
# IMPORTANT:
#   - Safe / read-only to system files (never modifies sm.conf or binaries).
#   - Sends a clean blank clear frame on exit (Ctrl+C / completion).
#   - Run while parked with ignition ON and CarPlay/AA nav idle so no other
#     source overwrites the HUD during the probe.
#   - Exact D-Bus bus address / path / signature may differ slightly by FW;
#     override with DBUS_ADDR / DEST / OBJ / IFACE or verify via Claude (T-008).
#
# Usage:
#   sh probe_hud_icons.sh                       # default undocumented IDs (19, 26..29, 61..80)
#   sh probe_hud_icons.sh --delay 2             # 2s per icon (default: 3s)
#   sh probe_hud_icons.sh --step                # press Enter between IDs
#   sh probe_hud_icons.sh --dry-run             # print commands without sending
#   sh probe_hud_icons.sh --range 0 127         # scan full range 0..127
#   sh probe_hud_icons.sh 19 26 27 28 29 43     # explicit list of IDs

DELAY=3
STEP=0
DRY_RUN=0
IDS=""

# Defaults matching com.jci.vbs.navi (verify on live CMU with T-008)
DBUS_ADDR="${DBUS_ADDR:-unix:path=/tmp/dbus_service_socket}"
DEST="${DEST:-com.jci.vbs.navi}"
OBJ="${OBJ:-/com/jci/vbs/navi}"
IFACE="${IFACE:-com.jci.vbs.navi}"
MSG1_METHOD="${MSG1_METHOD:-SetHUDDisplayMsgReq}"
MSG2_METHOD="${MSG2_METHOD:-SetHUD_Display_Msg2}"

while [ $# -gt 0 ]; do
    case "$1" in
        --delay)
            DELAY="$2"; shift 2 ;;
        --step)
            STEP=1; shift ;;
        --dry-run)
            DRY_RUN=1; shift ;;
        --range)
            START="$2"; END="$3"; shift 3
            i="$START"
            while [ "$i" -le "$END" ]; do
                IDS="$IDS $i"
                i=$((i + 1))
            done
            ;;
        -h|--help)
            sed -n '2,25p' "$0"
            exit 0
            ;;
        *)
            IDS="$IDS $1"; shift ;;
    esac
done

# Default: undocumented gaps in MazdaIcon enum (hud_nav.h) + probe above 60
if [ -z "$IDS" ]; then
    IDS="19 26 27 28 29 61 62 63 64 65 66 67 68 69 70 71 72 73 74 75 76 77 78 79 80"
fi

# Note: exact struct packing matches VbsNaviHudDisplay (uqyqyy) & VbsNaviHudMsg2 (sy)
# from src/patches/blmjcicarplay/hud/hud_send.cpp.
send_hud() {
    icon="$1"
    dist="$2"
    unit="$3"
    label="$4"
    sync="$5"

    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[DRY-RUN] icon=$icon dist=$dist unit=$unit sync=$sync label=\"$label\""
        return 0
    fi

    DBUS_SESSION_BUS_ADDRESS="$DBUS_ADDR" dbus-send --type=method_call \
        --dest="$DEST" "$OBJ" "${IFACE}.${MSG1_METHOD}" \
        uint32:"$icon" uint16:"$dist" byte:"$unit" uint16:0 byte:0 byte:"$sync" >/dev/null 2>&1
    rc1=$?

    DBUS_SESSION_BUS_ADDRESS="$DBUS_ADDR" dbus-send --type=method_call \
        --dest="$DEST" "$OBJ" "${IFACE}.${MSG2_METHOD}" \
        string:"$label" byte:"$sync" >/dev/null 2>&1
    rc2=$?

    if [ "$rc1" -ne 0 ] || [ "$rc2" -ne 0 ]; then
        echo "WARN: dbus-send failed for icon=$icon (rc1=$rc1 rc2=$rc2)" >&2
    fi
}

cleanup() {
    echo ""
    echo "Clearing HUD..."
    send_hud 0 0 0 " " 1
}
trap cleanup INT TERM EXIT

if [ "$DRY_RUN" -eq 0 ] && ! command -v dbus-send >/dev/null 2>&1; then
    echo "ERROR: dbus-send not found on this host (use --dry-run on Mac)." >&2
    exit 1
fi

echo "=== HUD ECU Icon Probe ==="
echo "Bus: $DBUS_ADDR | Dest: $DEST | Obj: $OBJ"
echo "IDs:$IDS"
echo "Press Ctrl+C to stop (HUD will be cleared automatically)."
echo ""

sync=1
for id in $IDS; do
    label="ID=$id"
    echo "-> Showing $label"
    send_hud "$id" 100 1 "$label" "$sync"
    sync=$(( (sync % 7) + 1 ))
    if [ "$STEP" -eq 1 ]; then
        printf "   Press Enter for next (or note what appeared)... "
        read _dummy
    else
        sleep "$DELAY"
    fi
done

echo "Done."
