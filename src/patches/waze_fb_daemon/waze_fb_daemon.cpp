// waze_fb_daemon.cpp — Lightweight /dev/fb1 Waze CarPlay parser daemon
// Target: Mazda Connect 1 (CMU150), ARM Cortex-A9, glibc 2.11.1+
//
// Reads ONLY Y-luma bytes from UYVY422 /dev/fb1 (800x480 active page via pan).
// Never writes to /dev/fb1. Never touches Android Auto.
//
// Default driving-grade timers:
//   --poll-ms 300           (~3.3 fps)
//   --confirm 2             (2 consecutive matching reads -> ~0.3-0.6 s reaction)
//   --hold-ms 1200          (1.2 s hold after card disappears before CLEAR)
//   --iap2-silence-ms 2000  (instant yield on native iAP2; resume after 2.0 s silence)
//
// Host test modes:
//   --raw-y <file.y>        parse a single 800x480 raw Y file and print result
//   --batch-y <dir>         parse all *.y files in <dir> and print TSV summary

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/fb.h>
#include "../common/hud_log.h"   // hud_log=true -> /data_persist/log/hud_shim_waze.log
#endif

#include <string>
#include <vector>
#include <algorithm>

#include "waze_fb_ipc.h"
#include "waze_fb_parser.h"

static volatile sig_atomic_t g_stop = 0;

static void handle_sig(int) {
    g_stop = 1;
}

static uint64_t now_mono_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static bool is_iap2_active(const char* ts_path, int silence_ms) {
    FILE* fp = fopen(ts_path, "r");
    if (!fp) return false;
    unsigned long long file_mono_ms = 0;
    int got = fscanf(fp, "%llu", &file_mono_ms);
    fclose(fp);
    if (got != 1 || file_mono_ms == 0) return false;
    uint64_t cur_ms = now_mono_ms();
    if (cur_ms < file_mono_ms) return false; // e.g. stale file from previous boot
    return (cur_ms - file_mono_ms) < (uint64_t)silence_ms;
}

static bool same_maneuver(const WazeParseResult& a, const WazeParseResult& b) {
    if (a.mode != b.mode) return false;
    if (a.arrow != b.arrow) return false;
    if (a.roundabout_exit != b.roundabout_exit) return false;
    if (a.has_then != b.has_then) return false;
    if (a.then_arrow != b.then_arrow) return false;
    if (a.lane_count != b.lane_count) return false;
    for (int i = 0; i < a.lane_count; ++i) {
        if (a.lanes[i].shape != b.lanes[i].shape) return false;
        if (a.lanes[i].active != b.lanes[i].active) return false;
    }
    return true;
}

static bool same_distance(const WazeParseResult& a, const WazeParseResult& b) {
    return a.dist_unit == b.dist_unit && a.dist_dec == b.dist_dec;
}

static bool has_valid_distance(const WazeParseResult& r) {
    return (r.dist_unit == 1 || r.dist_unit == 3) && r.dist_dec > 0;
}

static bool is_nav_active(const WazeParseResult& r) {
    return (r.mode == WAZE_MODE_FULLSCREEN || r.mode == WAZE_MODE_DASH_ROUTE) &&
           r.arrow != WAZE_ARROW_NONE && r.arrow != WAZE_ARROW_UNKNOWN;
}

static void fill_packet(WazeHudPacket& pkt, const WazeParseResult& r, bool clear, uint32_t seq, uint64_t ts_ms) {
    memset(&pkt, 0, sizeof(pkt));
    pkt.magic = WAZE_FB_MAGIC;
    pkt.version = WAZE_FB_VERSION;
    pkt.clear = clear ? 1 : 0;
    pkt.mode = r.mode;
    pkt.theme_night = r.theme_night;
    pkt.arrow = clear ? WAZE_ARROW_NONE : r.arrow;
    pkt.mazda_icon = clear ? waze_hud_icon::BLANK : waze_arrow_to_mazda_icon(r.arrow);
    pkt.angle_deg10 = (int16_t)(r.angle_deg * 10.0f);
    pkt.has_then = clear ? 0 : r.has_then;
    pkt.then_arrow = clear ? WAZE_ARROW_NONE : r.then_arrow;
    pkt.then_icon = clear ? waze_hud_icon::BLANK : waze_arrow_to_mazda_icon(r.then_arrow);
    pkt.lane_count = clear ? 0 : r.lane_count;
    for (int i = 0; i < pkt.lane_count && i < WAZE_FB_MAX_LANES; ++i) {
        pkt.lane_shape[i] = r.lanes[i].shape;
        pkt.lane_active[i] = r.lanes[i].active;
    }
    pkt.roundabout_exit = clear ? 0 : r.roundabout_exit;
    pkt.dist_unit = clear ? 0 : r.dist_unit;
    pkt.dist_dec = clear ? 0 : r.dist_dec;
    if (!clear) strncpy(pkt.dist_str, r.dist_str, sizeof(pkt.dist_str) - 1);
    pkt.seq = seq;
    pkt.ts_ms = ts_ms;
}

static int send_packet(int sock_fd, const struct sockaddr_un& addr, const WazeHudPacket& pkt) {
    if (sock_fd < 0) return -1;
    ssize_t n = sendto(sock_fd, &pkt, sizeof(pkt), MSG_DONTWAIT,
                       (const struct sockaddr*)&addr, sizeof(addr));
    if (n < 0 && (errno == ENOENT || errno == ECONNREFUSED || errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0; // Receiver not listening yet; silently ignore
    }
    return (n == (ssize_t)sizeof(pkt)) ? 1 : -1;
}

static void print_tsv_line(const char* name, const WazeParseResult& r) {
    char lanes_buf[64];
    lanes_buf[0] = '\0';
    int off = 0;
    for (int i = 0; i < r.lane_count; ++i) {
        char c = '?';
        switch (r.lanes[i].shape) {
        case WAZE_LANE_STRAIGHT: c = 'S'; break;
        case WAZE_LANE_LEFT:     c = 'L'; break;
        case WAZE_LANE_RIGHT:    c = 'R'; break;
        case WAZE_LANE_FORK:     c = 'F'; break;
        default: break;
        }
        off += snprintf(lanes_buf + off, sizeof(lanes_buf) - off, "%s%s%c",
                        i ? "," : "", r.lanes[i].active ? "*" : "", c);
    }
    printf("%s\t%s\t%s\t%.1f\t%d\t%s\t%s\t%s\t%u\n",
           name,
           waze_mode_name(r.mode),
           waze_arrow_name(r.arrow),
           r.angle_deg,
           r.has_then,
           r.has_then ? waze_arrow_name(r.then_arrow) : "",
           lanes_buf,
           r.dist_str,
           (unsigned)r.roundabout_exit);
}

static bool load_raw_y(const char* path, uint8_t* y_buf) {
    FILE* fp = fopen(path, "rb");
    if (!fp) return false;
    size_t want = (size_t)WazeFbParser::W * WazeFbParser::H;
    size_t got = fread(y_buf, 1, want, fp);
    fclose(fp);
    return got == want;
}

#ifdef __linux__
static bool read_fb1_luma(int fb_fd, uint8_t* uyvy_row, uint8_t* y_buf, uint8_t* u_buf, uint8_t* v_buf) {
    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &vinfo) != 0) return false;
    if (ioctl(fb_fd, FBIOGET_FSCREENINFO, &finfo) != 0) return false;
    if (vinfo.xres < (uint32_t)WazeFbParser::W || vinfo.yres < (uint32_t)WazeFbParser::H) return false;

    off_t base = (off_t)vinfo.yoffset * (off_t)finfo.line_length;
    if (lseek(fb_fd, base, SEEK_SET) < 0) return false;

    const size_t row_bytes = (size_t)WazeFbParser::W * 2;
    for (int r = 0; r < WazeFbParser::H; ++r) {
        size_t need = row_bytes;
        uint8_t* dst = uyvy_row;
        while (need > 0) {
            ssize_t n = read(fb_fd, dst, need);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) continue;
                return false;
            }
            dst += n;
            need -= (size_t)n;
        }
        // Skip padding if line_length > 1600
        if (finfo.line_length > row_bytes) {
            lseek(fb_fd, (off_t)(finfo.line_length - row_bytes), SEEK_CUR);
        }
        // UYVY422: byte 0=U, 1=Y0, 2=V, 3=Y1
        uint8_t* y_dst = y_buf + r * WazeFbParser::W;
        uint8_t* u_dst = u_buf + r * (WazeFbParser::W / 2);
        uint8_t* v_dst = v_buf + r * (WazeFbParser::W / 2);
        for (int c = 0; c < WazeFbParser::W / 2; ++c) {
            u_dst[c] = uyvy_row[c * 4 + 0];
            y_dst[c * 2 + 0] = uyvy_row[c * 4 + 1];
            v_dst[c] = uyvy_row[c * 4 + 2];
            y_dst[c * 2 + 1] = uyvy_row[c * 4 + 3];
        }
    }
    return true;
}
#endif

static void usage(const char* prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --fb <path>              framebuffer device (default: /dev/fb1)\n"
            "  --sock <path>            Unix datagram socket (default: %s)\n"
            "  --ctl-sock <path>        Unix stream control socket for CarPlay wake/sleep (default: %s)\n"
            "  --always-on              keep /dev/fb1 open even without CarPlay client (bench debug)\n"
            "  --iap2-ts <path>         native iAP2 activity timestamp file (default: %s)\n"
            "  --poll-ms <N>            poll interval in ms (default: %d)\n"
            "  --confirm <N>            consecutive matching reads (default: %d)\n"
            "  --hold-ms <N>            hold timeout before CLEAR in ms (default: %d)\n"
            "  --iap2-silence-ms <N>    resume delay after iAP2 stops in ms (default: %d)\n"
            "  --stale-ms <N>           frozen-frame timeout before CLEAR in ms (default: %d)\n"
            "  --verbose                print state transitions to stdout\n"
            "  --raw-y <file.y>         host test: parse one 800x480 Y file\n"
            "  --batch-y <dir>          host test: parse all *.y files in dir\n",
            prog, WAZE_FB_SOCK_PATH, WAZE_FB_CTL_SOCK_PATH, WAZE_FB_IAP2_TS_PATH,
            WAZE_FB_DEFAULT_POLL_MS, WAZE_FB_DEFAULT_CONFIRM_FRAMES,
            WAZE_FB_DEFAULT_HOLD_MS, WAZE_FB_DEFAULT_IAP2_SILENCE_MS,
            WAZE_FB_DEFAULT_STALE_MS);
}

int main(int argc, char** argv) {
    const char* fb_path = "/dev/fb1";
    const char* sock_path = WAZE_FB_SOCK_PATH;
    const char* ctl_sock_path = WAZE_FB_CTL_SOCK_PATH;
    const char* iap2_ts_path = WAZE_FB_IAP2_TS_PATH;
    const char* raw_y_path = NULL;
    const char* batch_y_dir = NULL;
    int poll_ms = WAZE_FB_DEFAULT_POLL_MS;
    int confirm_n = WAZE_FB_DEFAULT_CONFIRM_FRAMES;
    int hold_ms = WAZE_FB_DEFAULT_HOLD_MS;
    int iap2_silence_ms = WAZE_FB_DEFAULT_IAP2_SILENCE_MS;
    int stale_ms = WAZE_FB_DEFAULT_STALE_MS;
    bool always_on = false;
    bool verbose = false;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--fb") && i + 1 < argc) fb_path = argv[++i];
        else if (!strcmp(argv[i], "--sock") && i + 1 < argc) sock_path = argv[++i];
        else if (!strcmp(argv[i], "--ctl-sock") && i + 1 < argc) ctl_sock_path = argv[++i];
        else if (!strcmp(argv[i], "--always-on")) always_on = true;
        else if (!strcmp(argv[i], "--iap2-ts") && i + 1 < argc) iap2_ts_path = argv[++i];
        else if (!strcmp(argv[i], "--poll-ms") && i + 1 < argc) poll_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--confirm") && i + 1 < argc) confirm_n = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--hold-ms") && i + 1 < argc) hold_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--iap2-silence-ms") && i + 1 < argc) iap2_silence_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--stale-ms") && i + 1 < argc) stale_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--raw-y") && i + 1 < argc) raw_y_path = argv[++i];
        else if (!strcmp(argv[i], "--batch-y") && i + 1 < argc) batch_y_dir = argv[++i];
        else if (!strcmp(argv[i], "--verbose")) verbose = true;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(argv[0]); return 0; }
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); usage(argv[0]); return 2; }
    }

    if (poll_ms < 50) poll_ms = 50;
    if (confirm_n < 1) confirm_n = 1;
    if (hold_ms < 200) hold_ms = 200;
    if (iap2_silence_ms < 200) iap2_silence_ms = 200;
    if (stale_ms < 500) stale_ms = 500;

    std::vector<uint8_t> y_buf((size_t)WazeFbParser::W * WazeFbParser::H, 0);

    // Host test: single raw Y file
    if (raw_y_path) {
        if (!load_raw_y(raw_y_path, &y_buf[0])) {
            fprintf(stderr, "Failed to read 800x480 Y file: %s\n", raw_y_path);
            return 1;
        }
        WazeParseResult r = WazeFbParser::analyze(&y_buf[0]);
        print_tsv_line(raw_y_path, r);
        return 0;
    }

    // Host test: directory of raw Y files
    if (batch_y_dir) {
        DIR* d = opendir(batch_y_dir);
        if (!d) { perror("opendir"); return 1; }
        std::vector<std::string> files;
        struct dirent* ent;
        while ((ent = readdir(d)) != NULL) {
            std::string n = ent->d_name;
            if (n.size() > 2 && n.substr(n.size() - 2) == ".y") {
                files.push_back(n);
            }
        }
        closedir(d);
        std::sort(files.begin(), files.end());
        for (size_t i = 0; i < files.size(); ++i) {
            std::string full = std::string(batch_y_dir) + "/" + files[i];
            if (load_raw_y(full.c_str(), &y_buf[0])) {
                WazeParseResult r = WazeFbParser::analyze(&y_buf[0]);
                print_tsv_line(files[i].c_str(), r);
            }
        }
        return 0;
    }

#ifndef __linux__
    fprintf(stderr, "Live /dev/fb1 mode is Linux-only. Use --raw-y or --batch-y on host.\n");
    return 1;
#else
    hud_log_init("waze");
    signal(SIGINT, handle_sig);
    signal(SIGTERM, handle_sig);

    int sock_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);

    int listen_fd = -1;
    int ctl_fd = -1;
    if (!always_on) {
        unlink(ctl_sock_path);
        listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (listen_fd < 0) {
            fprintf(stderr, "ctl socket() failed: %s\n", strerror(errno));
            return 1;
        }
        struct sockaddr_un caddr;
        memset(&caddr, 0, sizeof(caddr));
        caddr.sun_family = AF_UNIX;
        strncpy(caddr.sun_path, ctl_sock_path, sizeof(caddr.sun_path) - 1);
        if (bind(listen_fd, (struct sockaddr*)&caddr, sizeof(caddr)) != 0 ||
            listen(listen_fd, 2) != 0) {
            fprintf(stderr, "ctl bind/listen(%s) failed: %s\n", ctl_sock_path, strerror(errno));
            close(listen_fd);
            return 1;
        }
        chmod(ctl_sock_path, 0666);
    }

    int fb_fd = -1;
    std::vector<uint8_t> uyvy_row((size_t)WazeFbParser::W * 2, 0);
    const size_t y_size = (size_t)WazeFbParser::W * WazeFbParser::H;
    const size_t uv_size = (size_t)(WazeFbParser::W / 2) * WazeFbParser::H;
    std::vector<uint8_t> u_buf(uv_size, 128);
    std::vector<uint8_t> v_buf(uv_size, 128);
    std::vector<uint8_t> prev_y(y_size, 0);
    bool prev_y_valid = false;
    uint64_t last_frame_change_ms = 0;

    WazeParseResult last_raw;
    WazeParseResult active_state;
    int match_streak = 0;
    bool hud_showing = false;
    uint64_t last_nav_ms = 0;
    uint64_t last_send_ms = 0;
    uint32_t seq = 0;
    uint64_t wake_ms = now_mono_ms();
    unsigned long frames = 0;        // /dev/fb1 reads since WAKE
    bool fb_open_err = false, fb_read_err = false, send_err = false;   // log once per streak

    HUD_LOG("WAZE", "daemon start pid=%d always_on=%d poll=%dms hold=%dms stale=%dms iap2_silence=%dms",
            (int)getpid(), always_on ? 1 : 0, poll_ms, hold_ms, stale_ms, iap2_silence_ms);
    if (verbose) {
        fprintf(stderr, "waze-fb-daemon start: fb=%s sock=%s ctl=%s always_on=%d poll=%dms confirm=%d hold=%dms stale=%dms iap2_silence=%dms\n",
                fb_path, sock_path, ctl_sock_path, always_on ? 1 : 0,
                poll_ms, confirm_n, hold_ms, stale_ms, iap2_silence_ms);
    }

    while (!g_stop) {
        // IDLE mode: sleep with /dev/fb1 closed until CarPlay connects to ctl_sock_path.
        // Zero CPU and zero /dev/fb1 reads during Android Auto or stock Mazda menu.
        if (!always_on && ctl_fd < 0) {
            struct pollfd pfd;
            pfd.fd = listen_fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, -1);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pfd.revents & POLLIN) {
                int cfd = accept(listen_fd, NULL, NULL);
                if (cfd >= 0) {
                    ctl_fd = cfd;
                    prev_y_valid = false;
                    match_streak = 0;
                    hud_showing = false;
                    last_frame_change_ms = 0;
                    last_nav_ms = 0;
                    last_send_ms = 0;
                    wake_ms = now_mono_ms();
                    frames = 0;
                    fb_open_err = fb_read_err = send_err = false;
                    HUD_LOG("WAZE", "WAKE (CarPlay connected)");
                    if (verbose) fprintf(stderr, "[%llu] WAKE (CarPlay connected)\n", (unsigned long long)now_mono_ms());
                }
            }
            continue;
        }

        // Open /dev/fb1 only while active.
        if (fb_fd < 0) {
            fb_fd = open(fb_path, O_RDONLY);
            if (fb_fd < 0) {
                int err = errno;
                if (!fb_open_err) HUD_LOG("WAZE", "open(%s) failed: %s", fb_path, strerror(err));
                fb_open_err = true;
                if (verbose) fprintf(stderr, "open(%s) failed: %s\n", fb_path, strerror(err));
            } else {
                fb_open_err = false;
                HUD_LOG("WAZE", "%s opened", fb_path);
            }
        }

        uint64_t t_ms = now_mono_ms();

        // Instant yield to native iAP2 navigation
        if (is_iap2_active(iap2_ts_path, iap2_silence_ms)) {
            if (hud_showing) {
                WazeHudPacket pkt;
                fill_packet(pkt, active_state, true, ++seq, t_ms);
                send_packet(sock_fd, addr, pkt);
                hud_showing = false;
                HUD_LOG("WAZE", "CLEAR (native iAP2 active) seq=%u", seq);
                if (verbose) fprintf(stderr, "[%llu] CLEAR (native iAP2 active)\n", (unsigned long long)t_ms);
            }
            match_streak = 0;
        } else if (fb_fd >= 0 && (errno = 0, true) && read_fb1_luma(fb_fd, &uyvy_row[0], &y_buf[0], &u_buf[0], &v_buf[0])) {
            ++frames;
            if (fb_read_err) { fb_read_err = false; HUD_LOG("WAZE", "%s read OK again", fb_path); }
            bool frame_changed = !prev_y_valid ||
                (memcmp(&y_buf[0], &prev_y[0], y_size) != 0);
            if (frame_changed) {
                last_frame_change_ms = t_ms;
                memcpy(&prev_y[0], &y_buf[0], y_size);
                prev_y_valid = true;
            }
            bool frame_stale = prev_y_valid &&
                (t_ms - last_frame_change_ms) >= (uint64_t)stale_ms;

            WazeParseResult cur = WazeFbParser::analyze(&y_buf[0], &u_buf[0], &v_buf[0]);
            if (is_nav_active(cur) && !frame_stale) {
                last_nav_ms = t_ms;
                if (same_maneuver(cur, last_raw)) {
                    ++match_streak;
                } else {
                    last_raw = cur;
                    match_streak = 1;
                }
                if (match_streak >= confirm_n) {
                    bool man_changed = !hud_showing || !same_maneuver(cur, active_state);
                    bool dist_changed = hud_showing && has_valid_distance(cur) && !same_distance(cur, active_state);
                    bool heartbeat = hud_showing && (t_ms - last_send_ms) >= 2000ULL;
                    if (man_changed || dist_changed || heartbeat) {
                        active_state = cur;
                        hud_showing = true;
                        last_send_ms = t_ms;
                        WazeHudPacket pkt;
                        fill_packet(pkt, active_state, false, ++seq, t_ms);
                        bool sent = send_packet(sock_fd, addr, pkt) > 0;
                        if (!sent && !send_err)
                            HUD_LOG("WAZE", "send to %s failed: %s", sock_path, strerror(errno));
                        send_err = !sent;
                        if (man_changed)   // distance/heartbeat updates are in hud_shim_cp.log
                            HUD_LOG("WAZE", "PUSH seq=%u mode=%s arrow=%s dist=%s", seq,
                                    waze_mode_name(cur.mode), waze_arrow_name(cur.arrow), cur.dist_str);
                        if (verbose) {
                            fprintf(stderr, "[%llu] PUSH(%s) seq=%u ",
                                    (unsigned long long)t_ms,
                                    man_changed ? "MAN" : (dist_changed ? "DIST" : "HB"),
                                    seq);
                            print_tsv_line("fb1", active_state);
                            fflush(stdout);
                        }
                    }
                }
            } else {
                match_streak = 0;
                if (hud_showing && (t_ms - last_nav_ms) >= (uint64_t)hold_ms) {
                    WazeHudPacket pkt;
                    fill_packet(pkt, active_state, true, ++seq, t_ms);
                    send_packet(sock_fd, addr, pkt);
                    hud_showing = false;
                    HUD_LOG("WAZE", "CLEAR (%s) seq=%u", frame_stale ? "frame frozen" : "hold expired", seq);
                    if (verbose) fprintf(stderr, "[%llu] CLEAR (%s)\n", (unsigned long long)t_ms,
                                         frame_stale ? "frame frozen" : "hold expired");
                }
            }
        } else if (fb_fd >= 0 && !fb_read_err) {
            fb_read_err = true;
            HUD_LOG("WAZE", "%s read failed: %s", fb_path, strerror(errno));
        }

        // Sleep poll_ms OR wake immediately on CarPlay disconnect (EOF / HUP / ERR).
        if (!always_on && ctl_fd >= 0) {
            struct pollfd pfd;
            pfd.fd = ctl_fd;
            pfd.events = POLLIN | POLLHUP | POLLERR;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, poll_ms);
            if (pr > 0) {
                char buf[16];
                ssize_t rn = recv(ctl_fd, buf, sizeof(buf), MSG_DONTWAIT);
                bool disconnected = (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0 ||
                                    (rn == 0) ||
                                    (rn < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
                if (disconnected) {
                    if (hud_showing) {
                        WazeHudPacket pkt;
                        fill_packet(pkt, active_state, true, ++seq, now_mono_ms());
                        send_packet(sock_fd, addr, pkt);
                        hud_showing = false;
                    }
                    if (fb_fd >= 0) { close(fb_fd); fb_fd = -1; }
                    close(ctl_fd);
                    ctl_fd = -1;
                    match_streak = 0;
                    prev_y_valid = false;
                    HUD_LOG("WAZE", "SLEEP (CarPlay disconnected) awake=%lus frames=%lu",
                            (unsigned long)((now_mono_ms() - wake_ms) / 1000ULL), frames);
                    if (verbose) fprintf(stderr, "[%llu] SLEEP (CarPlay disconnected)\n", (unsigned long long)now_mono_ms());
                }
            }
        } else {
            usleep((useconds_t)poll_ms * 1000);
        }
    }

    if (hud_showing) {
        WazeHudPacket pkt;
        fill_packet(pkt, active_state, true, ++seq, now_mono_ms());
        send_packet(sock_fd, addr, pkt);
    }
    HUD_LOG("WAZE", "daemon stop");
    if (fb_fd >= 0) close(fb_fd);
    if (ctl_fd >= 0) close(ctl_fd);
    if (listen_fd >= 0) {
        close(listen_fd);
        unlink(ctl_sock_path);
    }
    if (sock_fd >= 0) close(sock_fd);
    return 0;
#endif
}
