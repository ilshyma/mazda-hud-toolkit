#ifndef WAZE_FB_IPC_H
#define WAZE_FB_IPC_H

#include <stdint.h>

// Local Unix datagram socket consumed by libpatch-blmjcicarplay.so
// Native iAP2 always takes priority; daemon yields immediately when
// /tmp/iap2_nav_ts (or socket feedback) shows iAP2 activity within 2000 ms.
#define WAZE_FB_SOCK_PATH     "/tmp/waze_fb_hud.sock"
#define WAZE_FB_CTL_SOCK_PATH "/tmp/waze_fb_ctl.sock"
#define WAZE_FB_IAP2_TS_PATH  "/tmp/iap2_nav_ts"

#define WAZE_FB_DEFAULT_POLL_MS         300   // ~3.3 fps
#define WAZE_FB_DEFAULT_CONFIRM_FRAMES  2     // ~0.3-0.6 s debounce
#define WAZE_FB_DEFAULT_HOLD_MS         1200  // 1.2 s hold on card loss
#define WAZE_FB_DEFAULT_IAP2_SILENCE_MS 3000  // yield immediately; resume after 3.0 s silence
#define WAZE_FB_DEFAULT_STALE_MS        3000  // frozen-frame timeout: CLEAR after 3.0 s of identical reads

#define WAZE_FB_MAX_LANES 6
#define WAZE_FB_MAGIC     0x575A4642u // "WZFB"
#define WAZE_FB_VERSION   1u

enum WazeMode : uint8_t {
    WAZE_MODE_OTHER        = 0,
    WAZE_MODE_BLACK_SCREEN = 1,
    WAZE_MODE_MAZDA_LOGO   = 2,
    WAZE_MODE_FULLSCREEN   = 3,
    WAZE_MODE_DASH_ROUTE   = 4,
    WAZE_MODE_DASH_IDLE    = 5,
};

enum WazeArrow : uint8_t {
    WAZE_ARROW_NONE         = 0,
    WAZE_ARROW_STRAIGHT     = 1,
    WAZE_ARROW_LEFT         = 2,
    WAZE_ARROW_RIGHT        = 3,
    WAZE_ARROW_SLIGHT_LEFT  = 4,
    WAZE_ARROW_SLIGHT_RIGHT = 5,
    WAZE_ARROW_UTURN        = 6,
    WAZE_ARROW_ROUNDABOUT   = 7,
    WAZE_ARROW_ARRIVAL      = 8,
    WAZE_ARROW_UNKNOWN      = 9,
};

enum WazeLaneShape : uint8_t {
    WAZE_LANE_EMPTY    = 0,
    WAZE_LANE_STRAIGHT = 1,
    WAZE_LANE_LEFT     = 2,
    WAZE_LANE_RIGHT    = 3,
    WAZE_LANE_FORK     = 4,
};

struct WazeLaneInfo {
    uint8_t shape;   // WazeLaneShape
    uint8_t active;  // 0 = dim/inactive, 1 = bright/active
    int16_t x0;
    int16_t x1;
};

struct WazeHudPacket {
    uint32_t magic;       // WAZE_FB_MAGIC
    uint8_t  version;     // WAZE_FB_VERSION
    uint8_t  clear;       // 1 = clear Waze overlay on HUD
    uint8_t  mode;        // WazeMode
    uint8_t  theme_night; // 0 = day, 1 = night

    uint8_t  arrow;       // WazeArrow
    uint8_t  mazda_icon;  // MazdaIcon (hud_nav.h)
    int16_t  angle_deg10; // arrow angle * 10 (e.g. 242 = 24.2 deg)

    uint8_t  has_then;    // 1 if uniform dark 'next' pill detected
    uint8_t  then_arrow;  // WazeArrow
    uint8_t  then_icon;   // MazdaIcon
    uint8_t  lane_count;  // 0..WAZE_FB_MAX_LANES

    uint8_t  lane_shape[WAZE_FB_MAX_LANES];
    uint8_t  lane_active[WAZE_FB_MAX_LANES];

    uint8_t  roundabout_exit; // 0 = unknown, 1..9 when matched
    uint8_t  dist_unit;       // 0 = unknown, 1 = meters, 3 = kilometers (matches hud_nav.h)
    uint16_t dist_dec;        // distance * 10 (e.g. 310m -> 3100, 3.2km -> 32)
    char     dist_str[16];    // NUL-terminated ASCII, e.g. "310m" or "3.2km"
    uint32_t seq;             // monotonic packet counter
    uint64_t ts_ms;           // CLOCK_MONOTONIC timestamp in ms
};

#endif // WAZE_FB_IPC_H
