// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Receiver bridge for waze-fb-daemon (/tmp/waze_fb_hud.sock).
// Native iAP2 always takes priority: call waze_fb_rx_mark_iap2() from native
// iAP2 nav callbacks (nav.cpp). Waze /dev/fb1 events are accepted only while
// native iAP2 has been silent for >= WAZE_FB_DEFAULT_IAP2_SILENCE_MS (2000 ms).

#ifndef LIBPATCH_BLMJCICARPLAY_WAZE_FB_RX_H
#define LIBPATCH_BLMJCICARPLAY_WAZE_FB_RX_H

void waze_fb_rx_start(void);
void waze_fb_rx_stop(void);
void waze_fb_rx_mark_iap2(void);

#endif // LIBPATCH_BLMJCICARPLAY_WAZE_FB_RX_H
