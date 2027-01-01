// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Receiver bridge for waze-fb-daemon (/tmp/waze_fb_hud.sock) with single-owner
// arbitration between native iAP2 (Apple Maps / Google Maps) and Waze /dev/fb1.
// Native iAP2 always takes priority: call waze_fb_rx_mark_iap2() from valid
// native iAP2 nav callbacks (nav.cpp). Waze /dev/fb1 events are accepted only
// while native iAP2 has been silent for >= 3000 ms.

#ifndef LIBPATCH_BLMJCICARPLAY_WAZE_FB_RX_H
#define LIBPATCH_BLMJCICARPLAY_WAZE_FB_RX_H

enum HudOwner {
    HUD_OWNER_NONE = 0,
    HUD_OWNER_IAP2 = 1,
    HUD_OWNER_WAZE = 2
};

void waze_fb_rx_start(void);
void waze_fb_rx_stop(void);
void waze_fb_rx_session_start(const char *from);
void waze_fb_rx_session_stop(void);
void waze_fb_rx_mark_iap2(void);
int  waze_fb_rx_get_owner(void);
void waze_fb_rx_clear_owner(int expected_owner);

#endif // LIBPATCH_BLMJCICARPLAY_WAZE_FB_RX_H
