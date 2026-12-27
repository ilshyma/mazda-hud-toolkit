#!/bin/sh
# Bridge between the CMU's native USB-update trigger and hud-mod/usb_run.sh.
# Trigger: jci-autoupdate on the USB starts the CMU's reflash scanner, which
# passes .up filenames to system() unsanitized (CVE-2024-8359 / ZDI-24-1191).
# Crafted .up filenames encode "sh /mnt/sd[abcd]1/t" via awk sprintf (the 't'
# trampoline deduplicates and calls this script).  Fallback for v58 and older:
# CMD_LINE=sh /mnt/sd*/tweaks.sh in dataRetrieval_config.txt (removed in v59+).
# Shows an Install/Uninstall/Status dialog, then delegates to usb_run.sh.
MYDIR=$(dirname "$(readlink -f "$0" 2>/dev/null || echo "$0")")
RUNNER="$MYDIR/hud-mod/usb_run.sh"
DLG=/jci/tools/jci-dialog
MOD_VER=$(cat "$MYDIR/hud-mod/VERSION" 2>/dev/null | tr -d '[:space:]')
: "${MOD_VER:=?}"
TITLE="HUD Patch v$MOD_VER"

hwclock --hctosys 2>/dev/null
echo 1 > "/sys/class/gpio/Watchdog Disable/value" 2>/dev/null

if [ ! -f "$RUNNER" ]; then
    $DLG --info --title="$TITLE" \
      --text="ERROR: hud-mod folder not found on USB.\nRecreate the stick with the toolkit." \
      --no-cancel &
    sleep 15; killall -q jci-dialog; exit 1
fi

if [ -f /data_persist/oem-aa-mod/libpatch-svcjcinavi.so ]; then
    CUR_VER=$(cat /data_persist/oem-aa-mod/.version 2>/dev/null | tr -d '[:space:]')
    if [ -n "$CUR_VER" ] && [ "$CUR_VER" != "$MOD_VER" ]; then
        $DLG --3-button-dialog --title="$TITLE" \
          --text="HUD patch v$CUR_VER installed.\nUSB has v$MOD_VER." \
          --ok-label="Update" --cancel-label="Uninstall" --button3-label="Close"
        RC=$?
        if [ $RC -eq 0 ]; then
            sh "$RUNNER" install
        elif [ $RC -eq 1 ]; then
            sh "$RUNNER" uninstall
        fi
    else
        while true; do
            $DLG --3-button-dialog --title="$TITLE" \
              --text="HUD patch v${CUR_VER:-$MOD_VER} is installed." \
              --ok-label="Uninstall" --cancel-label="More..." --button3-label="Close"
            RC=$?
            if [ $RC -eq 0 ]; then
                sh "$RUNNER" uninstall
                break
            elif [ $RC -eq 1 ]; then
                $DLG --3-button-dialog --title="$TITLE" \
                  --text="HUD patch v${CUR_VER:-$MOD_VER}" \
                  --ok-label="Check Status" --cancel-label="Logs" --button3-label="Back"
                RC2=$?
                if [ $RC2 -eq 0 ]; then
                    sh "$RUNNER" status
                    break
                elif [ $RC2 -eq 1 ]; then
                    _LCUR=$(grep -i '^[[:space:]]*hud_log[[:space:]]*=' /data_persist/oem-aa-mod/libpatch.conf 2>/dev/null | tail -1 | sed 's/.*=[[:space:]]*//')
                    if echo "$_LCUR" | grep -qiE '^(true|yes|on|1)$'; then
                        _TBTN="Text OFF"
                        _TTXT="Text logs: ON"
                    else
                        _TBTN="Text ON"
                        _TTXT="Text logs: OFF"
                    fi
                    if ps | grep -v grep | grep -q '[a]uto_cap_waze.sh'; then
                        _WBTN="Waze OFF"
                        _WTXT="Waze capture: ON"
                    else
                        _WBTN="Waze ON"
                        _WTXT="Waze capture: OFF"
                    fi
                    $DLG --3-button-dialog --title="$TITLE — Logs" \
                      --text="$_TTXT\n$_WTXT" \
                      --ok-label="$_TBTN" --cancel-label="$_WBTN" --button3-label="Back"
                    RC3=$?
                    if [ $RC3 -eq 0 ]; then
                        sh "$RUNNER" log_toggle
                        break
                    elif [ $RC3 -eq 1 ]; then
                        sh "$RUNNER" waze_log_toggle
                        break
                    fi
                fi
            else
                break
            fi
        done
    fi
else
    $DLG --question --title="$TITLE" \
      --text="Install CarPlay + Android Auto HUD patch?" \
      --ok-label="Install" --cancel-label="Cancel"
    if [ $? -eq 0 ]; then
        sh "$RUNNER" install
    else
        $DLG --info --title="$TITLE" \
          --text="Cancelled. You can remove the USB drive." --no-cancel &
        sleep 10; killall -q jci-dialog
    fi
fi
