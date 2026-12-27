# Waze CarPlay `/dev/fb1` Capture & Turn Card Measurements (2026-12-24)

## Framebuffer Format (Verified on CMU150)
- **Device:** `/dev/fb1` (readable under `cmu`)
- **Buffer:** `800×1440`, 16bpp **UYVY422**, triple-buffered (`3 × 800×480`, `768 000` B/page)
- **Active page offset:** `/sys/class/graphics/fb1/pan` (`0,0` → page 0, `0,480` → page 1, `0,960` → page 2)
- **Conversion on Mac:**
  ```sh
  ffmpeg -f rawvideo -pixel_format uyvy422 -video_size 800x480 -i frame.uyvy frame.png
  ```

## Verified Turn Card Coordinates (Waze Fullscreen, 800×480, Day)
Pure black card background (`R<20, G<20, B<20` / low `Y` in UYVY422).

| State | Sample | `card_x` | `card_y` | Size (`w×h`) |
| --- | --- | --- | --- | --- |
| Toolbar hidden | `fb1_001_p1_up1073s.png` | `91..449` | `8..144` | `359×137` |
| Toolbar visible (`Стоп` / search) | `fb1_015_p0_up1217s.png` | `91..449` | `88..225` | `359×138` |

**Key finding:** When the user taps the screen and the top toolbar appears, the turn card shifts down by **exactly `+80 px`** (`y=8 → y=88`), while all internal coordinates remain pixel-identical:
- **Icon / arrow + distance row:** `rel_y=[26..69]` (`h=44`), `rel_x=[28..165]` (for `50 m` + arrival icon)
- **Street / destination row:** `rel_y=[94..117]` (`h=24`)

## Still Needed for Goal 2 Parser
- Waze Fullscreen with regular turn arrows, roundabouts, forks, and lane strips
- Waze in CarPlay Dashboard (split-screen) with an active route
- Night theme (both Fullscreen and Dashboard)
- Google Maps active route (optional comparison)

## Working Autostart Daemon on CMU
- Script: `/data_persist/oem-aa-mod/auto_cap_waze.sh --watch 10 0` (`PID 25183` verified)
- Autostart: `/jci/scripts/stage_wifi.sh` (backup: `/data_persist/oem-aa-mod/stage_wifi.sh.bak.pre-fbcap`)
- Safety: skips `NNG/`/`nng/`/`content/map/`; requires `WAZE_CAP` marker file in USB root; auto `remount,rw` on marked drives; dual-USB failover at `< 200 MB` free; `max_frames=0` (unlimited).
