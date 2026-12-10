# Waze iOS HUD via CarPlay AltScreen — Implementation Plan

**Branch:** `feature/altscreen-waze`  
**Target:** Mazda Connect (CMU150)  
**Existing Components Reused:** `libpatch-carplayd.so`, `libpatch-blmjcicarplay.so`, `libpatch-svcjcinavi.so`

## 1. Background & Objective

On iOS CarPlay, Apple Maps and Google Maps send structured turn-by-turn route guidance over iAP2 (`0x8058` / `0x8059`), which `libpatch-blmjcicarplay.so` already forwards to `libpatch-svcjcinavi.so` for the Mazda HUD. **Waze on iOS does not emit iAP2 route guidance**—instead, it renders turn-by-turn banners and lane guidance on the secondary CarPlay instrument cluster video stream (**AltScreen**, AirPlay stream `type=111`).

The objective of this branch is to:
1. Bring up a secondary CarPlay AltScreen (`400x240`, `10 fps`) inside `carplayd`.
2. Intercept and extract Waze navigation cues from that video stream.
3. Feed them into the existing HUD bridge (`blmjcicarplay` -> `svcjcinavi`) without breaking native iAP2 navigation.

## 2. Current Baseline

- `src/patches/carplayd/carplayd_shim.cpp` provides a Phase 1 `LD_PRELOAD` shim for `carplayd` (`files/libpatch-carplayd.so`).
- Hooks verified against `libAirPlaySupport.so` (ARM EABI):
  - `ScreenCreate(CFDictionaryRef params, CFDictionaryRef config)`
  - `ScreenRegister(void* screen)` — registers the OEM display and appends a secondary `400x240` cluster display
  - `ScreenStreamCreate(CFDictionaryRef inOptions, void** outStream)`
  - `ScreenStreamSetAVCC(void* stream, const uint8_t* data, size_t size)`
  - `ScreenStreamProcessData(void* stream, const uint8_t* data, size_t size, uint64_t displayTime, void* options, void* completion)`

## 3. Minimum Viable Plan (MVP): Arrow + Distance + Street Name

### Phase 1 — Verify AltScreen Stream Bring-Up (`type=111`)
1. Rebuild `files/libpatch-carplayd.so` and deploy via `toolkit.sh`.
2. Connect an iPhone running Waze and inspect `/tmp/carplayd_alt.log`:
   - **Success case:** `ScreenStreamCreate #2` + `SetAVCC` + `ProcessData` appear for the secondary display.
   - **Fallback case (only `#1` opens):**
     - Assign a distinct `uuid` and set `features=0`, `primaryInputDevice=0` on the cluster `ScreenCreate` dictionary so `AirPlayReceiverSessionScreen_CopyDisplaysInfo` exposes two distinct displays.
     - Based on VAG/BMW AltScreen research (`harman-f/mhi2_altscreen_carplay`, `1mikew/mst2-altscreen-carplay`), hook `AirPlayCreateModesDictionary` / `AirPlayReceiverServerSetProperty` in `carplayd` to advertise `"altScreen"` in `enabledFeatures`.

### Phase 2 — Stream Isolation & Low-Cost H.264 Decoding
1. Identify which `ScreenStreamRef` belongs to the secondary display (via `ScreenStreamCreate` order or `ScreenStreamSetWidthHeight` `400x240` vs `800x480`).
2. **Do not** pass AltScreen frames to OEM `CarPlayScreenStart` / display rendering—intercept them in `carplayd_shim.cpp` and return `0` (`noErr`) so the main CMU screen is untouched.
3. Convert `SetAVCC` extradata (SPS/PPS) and `ProcessData` AVCC NALUs to Annex-B, decoding only at `1-2 fps` (starting on IDR keyframes) to keep CMU Cortex-A9 CPU and RAM usage low.

### Phase 3 — Visual Extraction from Waze AltScreen Frames
Because the AltScreen layout at `400x240` has fixed banner geometry:
1. **Maneuver Arrow (ROI #1):** Extract a binary mask of the turn icon and classify against 12–15 Waze icon templates -> map directly to `NaviTurns` (`1..60`) already supported by `libpatch-svcjcinavi.so`.
2. **Distance & Street Name (ROI #2):** Run lightweight cropped OCR only on the text banner, throttled to every `1.5-2 s` with state deduplication, plus Cyrillic-to-Latin transliteration for HUD font compatibility.

### Phase 4 — Bridge into Existing HUD Pipeline & Source Arbitration
1. Send parsed `(turn_id, distance, unit, street)` from `carplayd_shim` over local IPC (Unix domain socket or `/tmp` shared state) to `libpatch-blmjcicarplay.so` -> `libpatch-svcjcinavi.so`.
2. **Arbitration rule:** Native iAP2 (`0x8058` / `0x8059`, Apple Maps / Google Maps) always takes priority. Only when iAP2 has been silent for `> 3 s` and AltScreen reports an active navigation banner does the bridge forward Waze data to the HUD.

## 4. Extended Plan (Separate Stage): Hybrid Mode & Lane Guidance

1. **Map Mode / Active Route Detection:** Distinguish active turn-by-turn navigation from free-roam map browsing by checking banner presence in the AltScreen ROI, clearing the HUD cleanly when no route is active so stale arrows never linger.
2. **Lane Guidance (ROI #3):** Segment Waze's lane-arrow strip horizontally, detect active/recommended lanes by luminance/contrast, and forward lane states to `svcjcinavi` (gated by HUD ECU capability).

## 5. External Reference Projects

- `harman-f/mhi2_altscreen_carplay` — `enabledFeatures` `"altScreen"` gating and Type-111 transport findings
- `1mikew/mst2-altscreen-carplay` — Dual-display Type-111 handling and AVCC/SPS/PPS runtime initialization
- `luka-dev/mib2q-carplay-rgi` — AltScreen stream `type=111` protocol notes
- `aberbic/Audi-MHI2-Virtual-Cockpit-Altscreen-CarPlay-AndroidAuto` — Cluster geometry (`features=0`, `input=none`)
