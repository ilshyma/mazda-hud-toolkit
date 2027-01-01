// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Receives compact WazeHudPacket datagrams from waze-fb-daemon on
// /tmp/waze_fb_hud.sock and feeds them into hud_send.cpp when native iAP2
// turn-by-turn has been silent for >= 3.0 s.

#include "waze_fb_rx.h"
#include "hud_send.h"
#include "../patch.h"
#include "../../waze_fb_daemon/waze_fb_ipc.h"
#include "../../blmjciaapa/hud/hud_lane.h"
#include "common/hud_log.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

extern void hud_request_clear(void);
extern "C" void nav_request_reset(void);

namespace {

constexpr long kIap2ToWazeSilenceMs = (long)WAZE_FB_DEFAULT_IAP2_SILENCE_MS;

std::atomic<bool> g_rx_stop{false};
std::atomic<bool> g_session_active{false};
std::atomic<int>  g_ctl_fd{-1};
std::atomic<int>  g_ctl_fail_errno{0};   // last logged connect() errno, 0 = none
std::atomic<int>  g_owner{HUD_OWNER_NONE};
std::atomic<long> g_last_iap2_ms{0};
std::atomic<long> g_last_ts_touch_ms{0};
pthread_t         g_rx_thread = 0;
bool              g_rx_up     = false;

static void ctl_close()
{
    int fd = g_ctl_fd.exchange(-1, std::memory_order_acq_rel);
    if (fd >= 0) close(fd);
}

static void ctl_ensure_connected()
{
    if (!g_session_active.load(std::memory_order_acquire)) {
        ctl_close();
        return;
    }
    if (g_ctl_fd.load(std::memory_order_relaxed) >= 0) return;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    struct sockaddr_un caddr;
    memset(&caddr, 0, sizeof(caddr));
    caddr.sun_family = AF_UNIX;
    strncpy(caddr.sun_path, WAZE_FB_CTL_SOCK_PATH, sizeof(caddr.sun_path) - 1);
    if (connect(fd, (struct sockaddr*)&caddr, sizeof(caddr)) == 0) {
        // OEM callback thread and rx_main may both get here: keep one connection only,
        // a leaked second one would never let the daemon go back to sleep.
        int none = -1;
        if (!g_ctl_fd.compare_exchange_strong(none, fd, std::memory_order_acq_rel)) {
            close(fd);
            return;
        }
        g_ctl_fail_errno.store(0, std::memory_order_relaxed);
        HUD_LOG("CP-waze", "connected to %s (daemon awake)", WAZE_FB_CTL_SOCK_PATH);
        if (!g_session_active.load(std::memory_order_acquire)) ctl_close();   // session ended meanwhile
    } else {
        int err = errno;
        close(fd);
        // Retried every second: log only the first failure and changes of the reason.
        if (g_ctl_fail_errno.exchange(err, std::memory_order_relaxed) != err)
            HUD_LOG("CP-waze", "connect to %s failed: %s (daemon not running?), retrying every 1 s",
                    WAZE_FB_CTL_SOCK_PATH, strerror(err));
    }
}

static long now_mono_ms()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + (long)(ts.tv_nsec / 1000000L);
}

static bool map_waze_arrow_to_proto(uint8_t waze_arrow,
                                    int16_t angle_deg10,
                                    uint32_t& turn_event,
                                    uint32_t& turn_side,
                                    int32_t&  turn_angle)
{
    turn_event = 0;
    turn_side  = 3; // UNSPECIFIED
    turn_angle = 0;
    switch (waze_arrow) {
    case WAZE_ARROW_STRAIGHT:
        turn_event = 14; turn_side = 3; return true;
    case WAZE_ARROW_LEFT:
        turn_event = 4;  turn_side = 1; return true;
    case WAZE_ARROW_RIGHT:
        turn_event = 4;  turn_side = 2; return true;
    case WAZE_ARROW_SLIGHT_LEFT:
        turn_event = 3;  turn_side = 1; return true;
    case WAZE_ARROW_SLIGHT_RIGHT:
        turn_event = 3;  turn_side = 2; return true;
    case WAZE_ARROW_UTURN:
        turn_event = 6;  turn_side = 1; return true;
    case WAZE_ARROW_ROUNDABOUT:
        // Exit angle estimated from the map route polyline (0 = straight/neutral 43/55;
        // non-zero selects the nearest 30 deg sector glyph in hud_send::roundabout_icon).
        turn_event = 13; turn_side = 2; turn_angle = (int32_t)(angle_deg10 / 10); return true;
    case WAZE_ARROW_ARRIVAL:
        turn_event = 19; turn_side = 3; return true;
    default:
        return false;
    }
}

static void map_waze_lanes(const WazeHudPacket& pkt, uint8_t out[8])
{
    std::memset(out, 0, 8);
    uint8_t cnt = pkt.lane_count;
    if (cnt > WAZE_FB_MAX_LANES) cnt = WAZE_FB_MAX_LANES;
    if (cnt > 8) cnt = 8;
    for (uint8_t i = 0; i < cnt; ++i) {
        OemLaneCode code = OEM_LANE_NONE;
        switch (pkt.lane_shape[i]) {
        case WAZE_LANE_STRAIGHT:
            code = pkt.lane_active[i] ? OEM_LANE_STRAIGHT : OEM_LANE_NR_STRAIGHT; break;
        case WAZE_LANE_LEFT:
            code = pkt.lane_active[i] ? OEM_LANE_LEFT : OEM_LANE_NR_LEFT; break;
        case WAZE_LANE_RIGHT:
            code = pkt.lane_active[i] ? OEM_LANE_RIGHT : OEM_LANE_NR_RIGHT; break;
        case WAZE_LANE_FORK:
            code = pkt.lane_active[i] ? OEM_LANE_COMBO_FORK : OEM_LANE_NR_COMBO_FORK; break;
        default:
            break;
        }
        out[i] = oem_lane_glyph(code, OEM_LANE_TABLE_B);
    }
}

static void* rx_main(void*)
{
    int fd = -1;
    for (int attempt = 0; !g_rx_stop.load(std::memory_order_relaxed); ++attempt) {
        unlink(WAZE_FB_SOCK_PATH);
        fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        if (fd < 0) {
            LOGE("waze_fb_rx: socket() failed (attempt %d): %s", attempt, strerror(errno));
            sleep(1);
            continue;
        }

        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        strncpy(addr.sun_path, WAZE_FB_SOCK_PATH, sizeof(addr.sun_path) - 1);

        if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
            LOGE("waze_fb_rx: bind(%s) failed (attempt %d): %s",
                 WAZE_FB_SOCK_PATH, attempt, strerror(errno));
            close(fd);
            fd = -1;
            sleep(1);
            continue;
        }
        break;
    }
    if (fd < 0 || g_rx_stop.load(std::memory_order_relaxed)) {
        if (fd >= 0) close(fd);
        g_rx_up = false;
        return nullptr;
    }
    chmod(WAZE_FB_SOCK_PATH, 0666);

    struct timeval tv;
    tv.tv_sec  = 0;
    tv.tv_usec = 250 * 1000; // 250 ms recv timeout for responsive shutdown
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    LOGE("waze_fb_rx: listening on %s (iAP2 silence >= %ldms)",
         WAZE_FB_SOCK_PATH, kIap2ToWazeSilenceMs);

    bool    hud_sender_up    = false;
    long    last_ctl_try_ms  = 0;
    // Freeze roundabout exit angle once inside/entering the circle (<= 20 m)
    // so rotated map frames at 0m do not flip the HUD icon mid-roundabout.
    bool    rb_latched       = false;
    uint8_t rb_latched_exit  = 0;
    int32_t rb_latched_angle = 0;
    while (!g_rx_stop.load(std::memory_order_relaxed)) {
        long loop_ms = now_mono_ms();
        if (g_session_active.load(std::memory_order_acquire) &&
            g_ctl_fd.load(std::memory_order_relaxed) < 0 &&
            (last_ctl_try_ms == 0 || (loop_ms - last_ctl_try_ms) >= 1000L)) {
            last_ctl_try_ms = loop_ms;
            ctl_ensure_connected();
        }
        WazeHudPacket pkt;
        ssize_t n = recv(fd, &pkt, sizeof(pkt), 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            LOGW("waze_fb_rx: recv error: %s", strerror(errno));
            continue;
        }
        if ((size_t)n != sizeof(pkt) || pkt.magic != WAZE_FB_MAGIC || pkt.version != WAZE_FB_VERSION) {
            continue;
        }

        // Native iAP2 always wins; Waze may take over only after >= 3000 ms silence.
        long last_iap2 = g_last_iap2_ms.load(std::memory_order_relaxed);
        long cur = now_mono_ms();
        if (last_iap2 > 0 && (cur - last_iap2) < kIap2ToWazeSilenceMs) {
            continue;
        }

        if (!hud_sender_up && !pkt.clear) {
            hud_send_start();
            hud_sender_up = true;
            HUD_LOG("CP-waze", "first packet -> hud_send_start()");
        }

        if (pkt.clear) {
            rb_latched       = false;
            rb_latched_exit  = 0;
            rb_latched_angle = 0;
            int expected = HUD_OWNER_WAZE;
            if (g_owner.compare_exchange_strong(expected, HUD_OWNER_NONE,
                                                std::memory_order_acq_rel)) {
                hud_request_clear();
                HUD_LOG("CP-waze", "CLEAR seq=%u", (unsigned)pkt.seq);
            }
            continue;
        }

        uint32_t turn_event = 0, turn_side = 3;
        int32_t  turn_angle = 0;
        if (!map_waze_arrow_to_proto(pkt.arrow, pkt.angle_deg10, turn_event, turn_side, turn_angle)) {
            continue;
        }

        if (pkt.arrow == WAZE_ARROW_ROUNDABOUT) {
            bool same_exit = rb_latched && (pkt.roundabout_exit == rb_latched_exit);
            bool close_or_inside = (pkt.dist_unit == 1 && pkt.dist_dec <= 200); // <= 20 m
            if (same_exit && close_or_inside) {
                turn_angle = rb_latched_angle;
            } else if (!same_exit || turn_angle != 0) {
                rb_latched       = true;
                rb_latched_exit  = pkt.roundabout_exit;
                rb_latched_angle = turn_angle;
            }
        } else {
            rb_latched       = false;
            rb_latched_exit  = 0;
            rb_latched_angle = 0;
        }

        int prev_owner = g_owner.exchange(HUD_OWNER_WAZE, std::memory_order_acq_rel);
        if (prev_owner == HUD_OWNER_IAP2) {
            nav_request_reset();
            HUD_LOG("CP-waze", "owner IAP2->WAZE (iAP2 silent >= %ldms)", kIap2ToWazeSilenceMs);
        }

        char road_label[32];
        if (pkt.arrow == WAZE_ARROW_ROUNDABOUT && pkt.roundabout_exit >= 1 && pkt.roundabout_exit <= 9) {
            snprintf(road_label, sizeof(road_label), "Exit %u", (unsigned)pkt.roundabout_exit);
        } else {
            road_label[0] = ' ';
            road_label[1] = '\0';
        }

        if (pkt.dist_unit == 1 || pkt.dist_unit == 3) {
            // hud_on_distance() divides display_distance by 100 -> multiply dist_dec by 100.
            hud_on_distance(0, 0, (int32_t)pkt.dist_dec * 100, (uint32_t)pkt.dist_unit);
        }
        hud_on_next_turn(road_label, turn_side, turn_event, turn_angle,
                         (int32_t)pkt.roundabout_exit);
        uint8_t oem_lanes[8];
        map_waze_lanes(pkt, oem_lanes);
        hud_on_lanes(oem_lanes);
        HUD_LOG("CP-waze", "PUSH seq=%u icon=%u dist=%s exit=%u ang=%d lanes=%u",
                (unsigned)pkt.seq, (unsigned)pkt.mazda_icon,
                pkt.dist_str, (unsigned)pkt.roundabout_exit, (int)turn_angle,
                (unsigned)pkt.lane_count);
    }

    ctl_close();
    close(fd);
    unlink(WAZE_FB_SOCK_PATH);
    g_rx_up = false;
    LOGE("waze_fb_rx: stopped");
    return nullptr;
}

} // namespace

void waze_fb_rx_mark_iap2(void)
{
    long cur = now_mono_ms();
    g_last_iap2_ms.store(cur, std::memory_order_relaxed);
    int prev_owner = g_owner.exchange(HUD_OWNER_IAP2, std::memory_order_acq_rel);
    if (prev_owner == HUD_OWNER_WAZE) {
        const uint8_t zero_lanes[8] = {};
        hud_on_lanes(zero_lanes);
        HUD_LOG("CP-iap2", "owner WAZE->IAP2 (instant preemption, lanes cleared)");
    }

    // Write CLOCK_MONOTONIC ms (<= 4 Hz) so daemon is immune to GPS/NTP wall-clock jumps.
    long prev_touch = g_last_ts_touch_ms.load(std::memory_order_relaxed);
    if (prev_touch == 0 || (cur - prev_touch) >= 250) {
        g_last_ts_touch_ms.store(cur, std::memory_order_relaxed);
        int fd = open(WAZE_FB_IAP2_TS_PATH, O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (fd >= 0) {
            char buf[32];
            int len = snprintf(buf, sizeof(buf), "%ld\n", cur);
            if (len > 0) (void)!write(fd, buf, (size_t)len);
            close(fd);
        }
    }
}

void waze_fb_rx_session_start(const char *from)
{
    // Called on every OEM callback (SendLocation repeats): log the transition only.
    if (!g_session_active.exchange(true, std::memory_order_acq_rel))
        HUD_LOG("CP-waze", "session started via %s", from ? from : "?");
    ctl_ensure_connected();
}

void waze_fb_rx_session_stop(void)
{
    bool was_active = g_session_active.exchange(false, std::memory_order_acq_rel);
    ctl_close();
    g_ctl_fail_errno.store(0, std::memory_order_relaxed);
    if (was_active) HUD_LOG("CP-waze", "session stopped (daemon put to sleep)");
}

int waze_fb_rx_get_owner(void)
{
    return g_owner.load(std::memory_order_acquire);
}

void waze_fb_rx_clear_owner(int expected_owner)
{
    if (expected_owner == HUD_OWNER_NONE) {
        g_owner.store(HUD_OWNER_NONE, std::memory_order_release);
        return;
    }
    int exp = expected_owner;
    g_owner.compare_exchange_strong(exp, HUD_OWNER_NONE, std::memory_order_acq_rel);
}

void waze_fb_rx_start(void)
{
    if (g_rx_up) return;
    g_rx_stop.store(false, std::memory_order_release);
    if (pthread_create(&g_rx_thread, nullptr, rx_main, nullptr) == 0) {
        g_rx_up = true;
    } else {
        LOGE("waze_fb_rx: pthread_create failed");
    }
}

void waze_fb_rx_stop(void)
{
    if (!g_rx_up) return;
    g_rx_stop.store(true, std::memory_order_release);
    pthread_join(g_rx_thread, nullptr);
    g_rx_up     = false;
    g_rx_thread = 0;
}
