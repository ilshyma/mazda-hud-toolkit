# CarPlay AltScreen (Waze HUD) — Engineering Notes & BMW/VAG Comparison

**Date:** 2026-12-20  
**Branch:** `feature/altscreen-waze` (VERSION `2.8.0`, merged `release-2.7.4` `v2.7.4.6` @ `1f2f260` via `50e0662` and remote CI `656a975` via `64881c6`)  
**Target:** Mazda Connect 1 (CMU150, FW `74.00.324A`, glibc `2.11.1`, ARM Cortex-A9)  
**Verified HUD base:** `libpatch-blmjcicarplay.so` (`d265c86535803e1eea921a50c59b044d`, 39,352 B), `libpatch-blmjciaapa.so` (`f6594200018619d61e631633886815b1`, 104,736 B)

---

## 1. What Was Accomplished & Verified Today

### Build & Deploy Baseline
- **Toolchain:** Must use `m3-toolchain` GCC 4.9.1 (Docker/Colima) — `zig c++` crashed on CMU (`core412-carplayd-SIGSEGV(11)`).
- **Visibility:** Never build `libpatch-carplayd.so` with `-fvisibility=hidden`; verify all hooks are exported as `T` with `nm -D`.
- **CFLite callbacks (solved):** CMU uses CFLite, not standard CoreFoundation. `kCFTypeDictionary*CallBacks` return `NULL`, while `kCFLDictionaryKeyCallBacksCFLTypes` (`0x2ac680dc` / `0x2ac730dc`) and `kCFLDictionaryValueCallBacksCFLTypes` (`0x2ac680f4` / `0x2ac730f4`) resolve via `dlsym(RTLD_DEFAULT, ...)`.
- **Child process guard:** `gst-plugin-scanner` inherits `LD_PRELOAD` harmlessly; `static bool ctor_logged` + `getpid()` + `/proc/self/cmdline` keeps logs clean.
- **Core dump timestamps:** CMU has no RTC/GPS sync at boot, so recent dumps are dated `Jan 1 1970`. Always sort `/tmp/mnt/data_persist/log/dumps/` by `coreNNN` number, **not** by mtime. (`core407-L_jciCARPLAY-SIGSEGV(11)` and `core408-[SM]SvcHostReqH-SIGSEGV(11)` are newer than `core405`/`core406` from Dec 7, 2026.)

### Exact ARM Signatures Verified from Firmware Binaries
- `libAirPlaySupport.so:0x2b38` — `ScreenCreate`:
  ```cpp
  OSStatus ScreenCreate(void** outScreen, CFDictionaryRef inParams);
  // 0 = kNoErr; writes ScreenRef to *outScreen. Earlier (params, config) signature was inverted.
  ```
- `libAirPlaySupport.so:0x306c` — `ScreenRegister(void* screen)`:
  Appends `screen` into internal `CFArray` (`CFArrayAppendValue`).
- `libAirPlay.so:0x1c508` — `AirPlayReceiverSessionScreen_CopyDisplaysInfo`:
  ```cpp
  CFDictionaryRef AirPlayReceiverSessionScreen_CopyDisplaysInfo(void* session, OSStatus* outErr);
  // Only calls ScreenCopyMain() (0x1c550). Ignores all other registered screens!
  // Caller at 0x7e0c..0x7e3c appends the single returned CFDictionaryRef to `displays` CFMutableArrayRef.
  ```
  Main display dict (8 keys): `widthPixels=800`, `heightPixels=480`, `widthPhysical=177`, `heightPhysical=99`, `maxFPS=60`, `primaryInputDevice=1`, `features=6`, `uuid`.
- `libAirPlay.so:0x1c200` — `AirPlayInfoArrayAddScreenDisplay`:
  5-argument helper taking `CFMutableArrayRef* ioArray` as `r0` (dereferences `[r0]`), **not** a `CFDictionaryRef`. Calling it on `CopyDisplaysInfo`'s result caused the black screen crash.
- `libAirPlay.so:0x18370` (caller `0xf554`) — `AirPlayReceiverSessionSetup`:
  ```cpp
  OSStatus AirPlayReceiverSessionSetup(void* session, CFDictionaryRef inRequest, CFDictionaryRef* outResponse);
  ```

### Proven Experiment: `CFArrayAppendValue` Injection & SPS Proof
- Hooked `CFArrayAppendValue` with an ultra-fast pointer-equality check (`value == g_last_main_display`) to inject `alt_dict` (`400x240`, `70x42 mm`, `10 fps`, `primaryInputDevice=0`, `features=0`, `uuid="e1e2e3e4-e5e6-47e8-a9ea-ebecedeeeff0"`).
- **Decoded H.264 SPS results:**
  - `main_dict` only (or `alt_dict` FIRST, `main_dict` LAST): `27 64 00 1F AC 13 14 50 32 0F 69 B8 08 08 30 36` → **`800×480`**, crisp image.
  - `main_dict` FIRST, `alt_dict` LAST: `27 64 00 1F AC 13 14 50 64 7E 9B 80 80 83 03 68` → **`400×240`**!
- **Key conclusion:** iOS **accepted** our `alt_dict` and generated a real `400×240` H.264 stream — but only **one** stream (`type=110`) ever exists in Mazda's `libAirPlay.so`.

### Negative Findings (Ruled Out)
- `libAirPlay.so` addresses `0x12e5c` and `0x13428` (`cmp r4, #111` / `cmp r0, #111`) are **NOT** `streamType=111` (AltScreen) — they are Linux errno checks (`ECONNREFUSED = 111`) in a socket helper after `AirPlayReceiverServerStopAllAudioConnections`.
- Inside `AirPlayReceiverSessionSetup` (`0x18370..0x1c200`) and `AirPlayReceiverSessionScreen_*` (`0x1c200..0x1d600`), the **only** video stream type is hardcoded `mov r2, #110` at `0x1a2f8`.
- Strings `"altScreen"` and `"enabledFeatures"` do not exist in `libAirPlay.so`, `libAirPlaySupport.so`, or `carplayd`.

### Current State of Code & CMU
- `src/patches/carplayd/carplayd_shim.cpp` now includes **8 hooks** (ready to build & test):
  `ScreenCreate`, `ScreenRegister`, `ScreenStreamCreate`, `ScreenStreamSetAVCC`, `ScreenStreamProcessData`, `AirPlayReceiverSessionScreen_CopyDisplaysInfo`, `CFArrayAppendValue` (`alt_dict` first, `main_dict` last), and the new logging-only `AirPlayReceiverSessionSetup` (with depth-2 recursive `CFArray`/`CFDictionary` dumping).
- **CMU rollback command** (restores clean `v2.7.4.6` CarPlay without `LD_PRELOAD`):
  ```bash
  sshpass -p jci ssh -o PubkeyAuthentication=no -o StrictHostKeyChecking=no -p 22 cmu@192.168.53.1 \
    'mount -o rw,remount / && cp /data_persist/oem-aa-mod/sm.conf.bak.pre-carplayd /jci/sm/sm.conf && rm -f /tmp/carplayd_alt.log && sync && mount -o ro,remount / && reboot'
  ```

---

## 2. Comparison with BMW & VAG AltScreen Implementations

| Layer | BMW iDrive 7 (`robertnisipeanu/idrive-apps`) | VAG MHI2 / MST2 (`harman-f`, `1mikew`, `CorsairCat`) | Mazda CMU150 (`mazda-hud-toolkit`) |
| --- | --- | --- | --- |
| **CarPlay stack** | Cinemo `libNmeCarPlay.so` (newer builds support dual streams; older `0.20.20` does not) | Harman/TechniSat `libairplay.so` (QNX 6.5) | Apple/JCI `libAirPlay.so` + `libAirPlaySupport.so` (Linux ARM, glibc 2.11.1) |
| **Display advertisement** | Patched `CINEMO_CARPLAY_DISPLAYS` / `/info` reply declares secondary display | Hook extends `/info` `displays` array with auxiliary descriptor (`type=111`, cluster size, `features=0`, `input=0`) | We already inject `alt_dict` into `displays` via `CopyDisplaysInfo` + `CFArrayAppendValue` — proven iOS reads it |
| **RTSP `SETUP` for `streamType=111`** | Patched `SETUP` stream-type dispatch handles `type=111` (older builds without it fall back to main screen capture!) | **Hook handles `type=111` itself**: detects `type=111` in `SETUP`, opens its own local TCP listening socket (e.g. `127.0.0.1:19820`), returns that `dataPort` in the `SETUP` response | **Missing!** Stock `libAirPlay.so` only has `mov r2, #110` (`0x1a2f8`) and silently ignores/never creates a socket for `type=111` |
| **Video consumer** | Routes H.264 stream to `cluster-render` (separate cluster / HUD display surface) | Direct H.264 → MPEG-TS → MOST150 (MHI2) or own `mm-renderer` context (MST2) — **zero CPU decoding** | Mazda HUD is **text/icon D-Bus (`HUDResp`)**, not a video display — we must decode ~1–2 fps keyframes + icon classify / OCR |
| **Older single-stream fallback** | `idrive-apps#8` (`0.20.20`): captures central CarPlay Dashboard map frame (~6 fps) with a format gate | Not needed (QNX dual stream works) | Completely viable! `ScreenStreamProcessData` already sees the live `800×480` H.264 stream in `carplayd_shim.cpp` |

### Why Theirs Works and Ours Doesn't (Yet)
1. **The single biggest gap:** On VAG (`mhi2`/`mst2`/`pcm4`) and BMW, the hook **does not wait for the stock AirPlay library to create a second `ScreenStream`**. The hook intercepts `SETUP` itself, sees `streamType=111`, allocates its **own TCP port**, and returns that `dataPort` to the iPhone. Our shim only hooked `ScreenRegister` and `CopyDisplaysInfo`, expecting Mazda's `libAirPlay.so` to open `ScreenStreamCreate #2` — which Mazda's `libAirPlay.so` has no code for.
2. **Protocol timing & `displays` order:** Because stock `libAirPlay.so` only keeps one screen stream (`type=110`), placing `alt_dict` last hijacked the single stream (`400×240`). Keeping `main_dict` last preserves `800×480` while letting us inspect `AirPlayReceiverSessionSetup`.
3. **Consumer mismatch:** BMW/VAG simply pipe raw H.264 to a virtual cockpit display with almost no CPU cost (~3%). On Mazda CMU150 (single/dual Cortex-A9 without VPU help in `carplayd`), we only need **low-FPS (0.5–1 Hz) banner parsing** for arrow + distance + street name.

---

## 3. Recommended Next Steps

1. **Test the already-written `AirPlayReceiverSessionSetup` hook (1 reboot)**
   - Rebuild `files/libpatch-carplayd.so` with `m3-toolchain`, verify 8 `T` exports (`nm -D`), deploy, connect iPhone + Waze.
   - Check `/tmp/carplayd_alt.log` for `SessionSetup inRequest` → does iOS send a `streams` entry with `type = 111` alongside `type = 110`?
   - Also check `coreNNN` sorted by number (not date) if tapping CarPlay still kicks back to the Mazda home screen.

2. **Branch on the `SessionSetup` result:**
   - **Case A — iOS sends `type = 111` in `SETUP`:**
     - Mirror the proven VAG/BMW architecture inside `carplayd_shim.cpp`:
       1. Open a local TCP listener (`bind(0)`) for the `type=111` stream.
       2. Insert `{ "type": 111, "dataPort": <port>, ... }` into `SessionSetup outResponse` `streams` array (leaving the `type=110` entry untouched for `800×480`).
       3. Receive the incoming `type=111` stream (verify whether encrypted with ChaCha/AES session key — same key passed to `AirPlayReceiverSessionScreen_SetSecurityInfo` / `SetChaChaSecurityInfo`).
       4. Decode keyframes at `0.5–1 fps`, crop Waze maneuver banner, classify arrow + OCR distance/street, send to `libpatch-blmjcicarplay.so` over local IPC when native iAP2 has been silent `> 3 s`.
   - **Case B — iOS does NOT send `type = 111` yet:**
     - Check missing `/info` fields required by iOS for auxiliary displays (compare `CopyDisplaysInfo` / `/info` payload against `mhi2_altscreen_carplay` and `mst2-altscreen-carplay` — e.g., `altScreen` / `viewAreas` / `safeArea` / `primaryInputDevice=0` / `features=0` in the top-level `/info` dictionary, not just inside `displays`).
   - **Case C (Pragmatic Fallback — like BMW iDrive 7 issue #8):**
     - If `type=111` decryption or CMU stability proves too heavy/fragile, keep `displays` untouched (zero risk to CarPlay UI or disconnects!) and decode **only IDR/keyframes (~0.5–1 fps)** from the existing `ScreenStreamProcessData` `800×480` stream inside `carplayd_shim.cpp` whenever Waze is on-screen and iAP2 is silent (`> 3 s`).
     - Big upside: works immediately without fighting Apple/JCI `SETUP` negotiation or `L_jciCARPLAY` crashes, at the cost of requiring Waze to be visible on the CarPlay screen/Dashboard.

3. **Safety Rule Before Leaving CarPlay Testing**
   - Always keep `sm.conf.bak.pre-carplayd` untouched and `reset_board="no"` on `carplayd` until Phase 1/2 is rock solid.

---

## 4. Revised Primary Plan — Main-Screen Turn Card Reader (`JustAnotherPU/waze-hud` Approach)

Based on `JustAnotherPU/waze-hud` (BMW iDrive 7, car-tested Nov 2026, `everythingpatched.com/posts/waze-hud/`):
- **Key insight:** Waze's cluster/AltScreen video stream often omits the turn-by-turn maneuver card (showing only a map + chevron/route arrow), whereas the **top-left turn card on the main `800×480` CarPlay screen always contains the arrow, distance, and street name**.
- **No `displays` injection, no `SETUP type=111`, no AirPlay encryption reverse-engineering.** We already receive the live `800×480` H.264 stream in `ScreenStreamSetAVCC` + `ScreenStreamProcessData` inside `carplayd_shim.cpp`.

### Proven Reading Algorithm (Lightweight for Cortex-A9)
1. **Arrow (no ML / no templates needed for basic turns):**
   - Binarize the icon ROI, find the two farthest points (stem vs. tip), compute angle:
     - `< 20°` → straight on
     - `20°–65°` → slight turn / fork (Waze forks ≈ `50°`)
     - `65°–165°` → normal / sharp turn (Waze plain turns ≈ `83°`)
     - `> 165°` → U-turn
   - Optional follow-up: add 3–5 binary masks specifically for **roundabouts, motorway exits, and arrival**, which the pure angle heuristic collapses into plain left/right.
2. **Distance & Street Name (no Tesseract):**
   - Match segmented glyphs against pre-rendered **`SF Pro Bold`** binary font templates (same approach as `waze-hud`'s `tools/hud_font_templates.py`; no proprietary font bundled in repo).
   - Runs in milliseconds in C++ on ARM with minimal RAM.
3. **Anti-Garbage & Safety Rules:**
   - **2 consecutive identical reads** required before changing the displayed maneuver or street.
   - **< 70% glyph match** → omit street/distance rather than showing garbled text.
   - **3 s hold / clear timeout:** hold last valid card up to 3 s across missed frames; clear HUD 3 s after the card disappears.
   - **Native iAP2 priority:** stay completely silent whenever Apple Maps / Google Maps send structured `0x8058` / `0x8059` route guidance (or OEM nav is active).

---

## 5. Project Goals & Milestones (v2.8.x)

- **Goal 1 — Safe Capture (zero CarPlay regression):**
  Remove `displays` / `CFArrayAppendValue` injection from the test build; keep passive `ScreenStreamSetAVCC` + `ScreenStreamProcessData` capture only. Record real `800×480` Waze frames across **all UI layouts** to measure exact ROI rectangles (arrow, distance, street):
  1. **Fullscreen Waze** (day + night) — Waze's own turn card inside the map view.
  2. **CarPlay Dashboard (split screen)** (day + night) — separate turn-by-turn widget card alongside music/calendar widgets (note: Dashboard mode also uses a consistent Apple widget layout and font).
  3. **LHD vs. RHD mirror awareness:** On RHD cars, the CarPlay dock and Dashboard widget column swap sides; either read `hud_config` or detect the dock edge so ROIs mirror automatically.
  4. **Negative frames (no route / another app open):** confirm format gate rejects non-nav screens cleanly.
  5. **Visual observations from real vehicle captures (`IMG_1493.HEIC` + `6DBE647E.MP4`, 2026-12-20 — **Apple Maps**, NOT Waze!):**
     - **Important:** Both captures show **Apple Maps** (which already emits native iAP2 HUD guidance as seen on the windshield HUD in `6DBE647E.MP4`), so **do not use their ROI coordinates as Waze's final template** — still capture real Waze frames for Goal 1.
     - **Dashboard split-screen (`6DBE647E.MP4`, Zaporoska `40 m`):** Shows Apple's standardized navigation widget layout (main arrow + distance + street + bottom lane strip `↰ ↑`), which is very close to how CarPlay Dashboard displays Waze too.
     - **Fullscreen Apple Maps (`IMG_1493.HEIC`, A4 → Jarosław):** Shows how lane arrows (`↑ ↑ ↗`) replace the standalone large arrow above `350 m` / `[880] to Jarosław`, plus a high-contrast circular red-ring speed limit badge (`100`) under the compass (`NW`). For Waze, verify whether Waze renders a speed limit sign in a fixed corner too.
- **Goal 2 — Minimal Offline Decoder & Parser:**
  Build a host-tested C++ parser (angle-based arrow classifier + `SF Pro` glyph matcher + 2-read / 70% / 3 s gating) verified against captured Waze day/night frames before deploying to CMU.
- **Goal 3 — On-CMU Integration (background thread):**
  Decode only ~0.5–1 fps (or IDR keyframes) in a low-priority thread inside `carplayd_shim.cpp` with CPU/RAM checks (`top`). Send `(turn_id, dist, unit, street)` to `libpatch-blmjcicarplay.so` over `/tmp` or a Unix socket only when iAP2 has been silent `> 3 s`.
- **Goal 4 — Roundabouts & Polish (v2.8.x+):**
  Add binary masks for roundabouts / exits / arrival, test Cyrillic/transliteration handling for street names, and keep `AltScreen (type=111)` documented as an optional future research track (in case users want Waze HUD while Spotify/Home is open on the main screen).

---

## 6. Global Navigation Apps — CarPlay Route Guidance / Bus Data Support

Verified from Apple CarPlay docs, `luka-dev/mib2q-carplay-rgi` (`THIRD_PARTY_NAV_APPS.md`), `edzenis/mib2high-carplay-altscreen-rgi`, and public app documentation:

| App | Primary Regions | CarPlay iAP2 / RGI (`0x8058` / `0x5202`) | Notes for Mazda HUD Toolkit |
| --- | --- | --- | --- |
| **Apple Maps** | US, UK, EU, Global | **Yes** (native) | Works out of the box via `blmjcicarplay`. |
| **Google Maps** | Global | **Yes** (native) | Works out of the box via `blmjcicarplay` (minor distance/first-maneuver edge cases addressed in `v2.7.4.5`–`v2.7.4.6`). |
| **Waze** | US, EU, Ukraine, Poland, Israel, LATAM | **No** (`sourceSupportsRouteGuidance = 0` on tested 5.23/5.24 builds) | Draws guidance inside map/turn card only. **Main target** of our pixel-reading plan. |
| **AMap (Gaode)** | China | **Yes** (confirmed in `mib2q-carplay-rgi` when CarPlay guidance toggle is enabled) | Uses slightly different icon-ID mapping (e.g., `CP28/29/30` roundabout semantics differ from Baidu). |
| **Baidu Maps** | China | **Partial / different mapping** | Referenced in `mib2q-carplay-rgi` as having distinct icon-ID conversion vs. AMap; verify live iAP2 payloads before claiming full support. |
| **Naver Map** | South Korea | **Listed by Apple for cluster/HUD** (HUD mode added Aug 2024) | Verify live iAP2 turn telemetry (`0x8058`/`0x8059`) on CMU before promising full HUD arrows. |
| **KakaoNavi** | South Korea | **Listed by Apple as CarPlay cluster-capable** | Note: *Kakao Map* does **not** support CarPlay; drivers must use *KakaoNavi*. iAP2 turn payload unverified on Mazda. |
| **NAVITIME** | Japan | **Listed by Apple as CarPlay cluster-capable** | Primary local CarPlay nav option in Japan; verify iAP2 payload if users report it. |
| **Sygic GPS Navigation** | EU, Eastern Europe, Global | **Yes (select vehicles / cluster support added)** | Apple lists *Sygic Car Navigation* among cluster-capable apps; exact `0x8058` compatibility on Mazda CMU unverified. |
| **2GIS** | Russia, CIS, UAE | **Yes (publicly announced HUD / cluster display integration, Nov 2024)** | Advertises turn-by-turn output on CarPlay-integrated HUDs/clusters; unverified on Mazda CMU. |
| **Navitel / TomTom / HERE WeGo / OsmAnd / Yandex** | EU, Eastern Europe, CIS | **Unverified / varies by version** | Many offer their own phone-screen "HUD reflection mode" (not to be confused with CarPlay iAP2 Route Guidance!). Check actual `CP-in` logs from users before promising native HUD arrows. |

### Key Takeaway for `mazda-hud-toolkit`
- If an app sends standard CarPlay iAP2 Route Guidance (`0x8058`/`0x8059`), **it already works (or only needs icon-ID mapping tweaks like AMap's roundabout IDs)** via `libpatch-blmjcicarplay.so`.
- For users on apps that **do not** emit iAP2 (chiefly **Waze**, which is huge in Ukraine, Poland, EU, and the US), a lightweight main-screen card reader (`waze-hud`-style) is the cleanest universal path.
- Good idea for future user reports: ask testers on **AMap / Baidu / Naver / KakaoNavi / Sygic / TomTom / OsmAnd** to toggle HUD logging and share `CP-in` lines so we can verify real `event`/`side`/`angle`/`dist` payloads per app.

