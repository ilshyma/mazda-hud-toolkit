#ifndef WAZE_FB_PARSER_H
#define WAZE_FB_PARSER_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>

#include "waze_fb_ipc.h"
#include "waze_digits.h"

// Mazda HUD ECU glyph IDs (mirrors src/patches/blmjciaapa/hud/hud_nav.h)
namespace waze_hud_icon {
    static const uint8_t BLANK             = 0;
    static const uint8_t STRAIGHT          = 1;
    static const uint8_t LEFT              = 2;
    static const uint8_t RIGHT             = 3;
    static const uint8_t SLIGHT_LEFT       = 4;
    static const uint8_t SLIGHT_RIGHT      = 5;
    static const uint8_t DESTINATION       = 8;
    static const uint8_t U_TURN_LEFT       = 13;
    // Neutral straight-through RHT roundabout (37 + 6 = 43, since Waze renders
    // only a static ring + exit digit without a directional exit arrow head).
    static const uint8_t ROUNDABOUT_NEUTRAL = 43;
}

static inline uint8_t waze_arrow_to_mazda_icon(uint8_t arrow) {
    switch (arrow) {
    case WAZE_ARROW_STRAIGHT:     return waze_hud_icon::STRAIGHT;
    case WAZE_ARROW_LEFT:         return waze_hud_icon::LEFT;
    case WAZE_ARROW_RIGHT:        return waze_hud_icon::RIGHT;
    case WAZE_ARROW_SLIGHT_LEFT:  return waze_hud_icon::SLIGHT_LEFT;
    case WAZE_ARROW_SLIGHT_RIGHT: return waze_hud_icon::SLIGHT_RIGHT;
    case WAZE_ARROW_UTURN:        return waze_hud_icon::U_TURN_LEFT;
    case WAZE_ARROW_ROUNDABOUT:   return waze_hud_icon::ROUNDABOUT_NEUTRAL;
    case WAZE_ARROW_ARRIVAL:      return waze_hud_icon::DESTINATION;
    default:                      return waze_hud_icon::BLANK;
    }
}

static inline const char* waze_mode_name(uint8_t m) {
    switch (m) {
    case WAZE_MODE_BLACK_SCREEN: return "black_screen";
    case WAZE_MODE_MAZDA_LOGO:   return "mazda_logo";
    case WAZE_MODE_FULLSCREEN:   return "waze_fs";
    case WAZE_MODE_DASH_ROUTE:   return "dash_route";
    case WAZE_MODE_DASH_IDLE:    return "dash_idle";
    default:                     return "other";
    }
}

static inline const char* waze_arrow_name(uint8_t a) {
    switch (a) {
    case WAZE_ARROW_STRAIGHT:     return "STRAIGHT";
    case WAZE_ARROW_LEFT:         return "LEFT";
    case WAZE_ARROW_RIGHT:        return "RIGHT";
    case WAZE_ARROW_SLIGHT_LEFT:  return "SLIGHT_LEFT";
    case WAZE_ARROW_SLIGHT_RIGHT: return "SLIGHT_RIGHT";
    case WAZE_ARROW_UTURN:        return "UTURN";
    case WAZE_ARROW_ROUNDABOUT:   return "ROUNDABOUT";
    case WAZE_ARROW_ARRIVAL:      return "ARRIVAL";
    case WAZE_ARROW_UNKNOWN:      return "UNKNOWN";
    default:                      return "NONE";
    }
}

struct WazeRun {
    int s;
    int e;
};

struct WazeBox {
    int x0, y0, x1, y1;
    bool valid;
};

struct WazeParseResult {
    uint8_t mode;
    uint8_t theme_night;
    uint8_t toolbar_shift;
    uint8_t arrow;
    float   angle_deg;
    uint8_t has_then;
    uint8_t then_arrow;
    uint8_t lane_count;
    WazeLaneInfo lanes[WAZE_FB_MAX_LANES];
    uint8_t roundabout_exit;
    uint8_t dist_unit;
    uint16_t dist_dec;
    char dist_str[16];
    WazeBox card_box;
    WazeBox icon_box;
    WazeBox lane_box;
    int core_h;

    WazeParseResult() { memset(this, 0, sizeof(*this)); }
};

class WazeFbParser {
public:
    static const int W = 800;
    static const int H = 480;

    static void find_runs_1d(const uint8_t* flags, int n, int min_len, int max_gap,
                             std::vector<WazeRun>& out) {
        out.clear();
        int i = 0;
        while (i < n && !flags[i]) ++i;
        if (i >= n) return;
        int s = i, p = i;
        for (++i; i < n; ++i) {
            if (flags[i]) {
                if (i - p <= max_gap + 1) {
                    p = i;
                } else {
                    if (p - s + 1 >= min_len) {
                        WazeRun r = { s, p };
                        out.push_back(r);
                    }
                    s = p = i;
                }
            }
        }
        if (p - s + 1 >= min_len) {
            WazeRun r = { s, p };
            out.push_back(r);
        }
    }

    static double rect_mean(const uint8_t* y, int x0, int y0, int x1, int y1) {
        uint64_t sum = 0;
        int cnt = 0;
        for (int r = y0; r < y1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = x0; c < x1; ++c) { sum += row[c]; ++cnt; }
        }
        return cnt ? (double)sum / cnt : 0.0;
    }

    static double rect_std(const uint8_t* y, int x0, int y0, int x1, int y1) {
        double m = rect_mean(y, x0, y0, x1, y1);
        double sq = 0.0;
        int cnt = 0;
        for (int r = y0; r < y1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = x0; c < x1; ++c) {
                double d = row[c] - m;
                sq += d * d;
                ++cnt;
            }
        }
        return cnt ? sqrt(sq / cnt) : 0.0;
    }

    static uint8_t rect_max(const uint8_t* y, int x0, int y0, int x1, int y1) {
        uint8_t mx = 0;
        for (int r = y0; r < y1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = x0; c < x1; ++c) if (row[c] > mx) mx = row[c];
        }
        return mx;
    }

    static int rect_count_gt(const uint8_t* y, int x0, int y0, int x1, int y1, uint8_t thr) {
        int cnt = 0;
        for (int r = y0; r < y1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = x0; c < x1; ++c) if (row[c] > thr) ++cnt;
        }
        return cnt;
    }

    static int rect_median(const uint8_t* y, int x0, int y0, int x1, int y1) {
        uint32_t hist[256];
        memset(hist, 0, sizeof(hist));
        int total = 0;
        for (int r = y0; r <= y1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = x0; c <= x1; ++c) { hist[row[c]]++; ++total; }
        }
        int half = total / 2;
        int acc = 0;
        for (int v = 0; v < 256; ++v) {
            acc += (int)hist[v];
            if (acc >= half) return v;
        }
        return 0;
    }

    static uint8_t is_boot_or_black(const uint8_t* y) {
        if (rect_mean(y, 0, 0, W, H) < 12.0) return WAZE_MODE_BLACK_SCREEN;
        uint64_t bsum = 0;
        int bcnt = 0;
        for (int r = 0; r < 20; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = 0; c < W; ++c) { bsum += row[c]; ++bcnt; }
        }
        for (int r = 460; r < 480; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = 0; c < W; ++c) { bsum += row[c]; ++bcnt; }
        }
        double bmean = (double)bsum / bcnt;
        if (bmean < 12.0 && rect_max(y, 240, 120, 560, 360) > 150)
            return WAZE_MODE_MAZDA_LOGO;
        return 0;
    }

    static bool is_neutral_uv(const uint8_t* u, const uint8_t* v, int r, int c, int tol) {
        if (!u || !v) return true;
        int idx = r * (W / 2) + (c / 2);
        return abs((int)u[idx] - 128) <= tol && abs((int)v[idx] - 128) <= tol;
    }

    static bool detect_fullscreen_card(const uint8_t* y, int& bx0, int& top_y0, int& bx1, int& ext_y1, int& core_y1,
                                       const uint8_t* u = nullptr, const uint8_t* v = nullptr) {
        const int rx0 = 91, rx1 = 449;
        uint8_t row_ok[275];
        for (int r = 0; r < 275; ++r) {
            const uint8_t* row = y + r * W;
            int cnt = 0;
            for (int c = rx0; c < rx1; ++c) if (row[c] < 22 && is_neutral_uv(u, v, r, c, 4)) ++cnt;
            row_ok[r] = ((double)cnt / (rx1 - rx0) > 0.68) ? 1 : 0;
        }
        std::vector<WazeRun> runs;
        find_runs_1d(row_ok, 275, 36, 22, runs);
        if (runs.empty()) return false;
        int cy0 = runs[0].s;
        int cy1 = runs[0].e;

        const int cx0 = 82, cx1 = 475, cw = cx1 - cx0;
        uint8_t col_ok[400];
        int ch = cy1 - cy0 + 1;
        for (int i = 0; i < cw; ++i) {
            int c = cx0 + i;
            int cnt = 0;
            for (int r = cy0; r <= cy1; ++r) if (y[r * W + c] < 25 && is_neutral_uv(u, v, r, c, 4)) ++cnt;
            col_ok[i] = ((double)cnt / ch > 0.45) ? 1 : 0;
        }
        std::vector<WazeRun> cxs;
        find_runs_1d(col_ok, cw, 240, 18, cxs);
        if (!cxs.empty()) {
            bx0 = cx0 + cxs[0].s;
            bx1 = cx0 + cxs[0].e;
        } else {
            bx0 = rx0;
            bx1 = rx1;
        }

        top_y0 = cy0;
        int limit_top = std::max(4, cy0 - 65);
        while (top_y0 > limit_top) {
            int r = top_y0 - 1;
            int c0 = bx0 + 24, c1 = bx1 - 24;
            int cnt = 0, len = c1 - c0;
            if (len <= 0) break;
            for (int c = c0; c < c1; ++c) if (y[r * W + c] < 16) ++cnt;
            if ((double)cnt / len >= 0.35) {
                if (top_y0 - 1 < 8) break;
                --top_y0;
            } else {
                break;
            }
        }

        ext_y1 = cy1;
        int limit_bot = std::min(H, cy1 + 64);
        while (ext_y1 + 1 < limit_bot) {
            int r = ext_y1 + 1;
            int c0 = bx0 + 10, c1 = bx1 - 10;
            int cnt = 0, len = c1 - c0;
            if (len <= 0) break;
            for (int c = c0; c < c1; ++c) if (y[r * W + c] < 60) ++cnt;
            if ((double)cnt / len > 0.72) {
                ++ext_y1;
            } else {
                break;
            }
        }
        core_y1 = cy1;
        return true;
    }

    static bool detect_dashboard_card(const uint8_t* y, bool& active,
                                      const uint8_t* u = nullptr, const uint8_t* v = nullptr) {
        double top_mean = rect_mean(y, 465, 20, 775, 215);
        double bot_mean = rect_mean(y, 465, 240, 775, 455);
        double hgap_mean = rect_mean(y, 465, 222, 775, 234);
        double top_std = rect_std(y, 465, 20, 775, 215);
        double gap_std = rect_std(y, 440, 40, 455, 440);
        double map_mean = rect_mean(y, 100, 100, 420, 380);
        if (top_mean < 105.0 && bot_mean < 105.0 && hgap_mean < 115.0 &&
            top_std < 65.0 && gap_std >= 8.0 && gap_std < 45.0 && map_mean > 28.0) {
            if (u && v) {
                int neu = 0, tot = 0;
                for (int r = 30; r < 200; r += 4) {
                    for (int c = 475; c < 765; c += 4) {
                        if (is_neutral_uv(u, v, r, c, 15)) ++neu;
                        ++tot;
                    }
                }
                if (tot > 0 && (double)neu / tot < 0.70) return false;
            }
            int bright = rect_count_gt(y, 470, 25, 765, 195, 180);
            active = (bright > 600);
            return true;
        }
        return false;
    }

    static bool find_icon_box_in_band(const uint8_t* y, int xs0, int xs1, int ys0, int ys1,
                                      int max_icon_w, int merge_gap, WazeBox& box) {
        box.valid = false;
        if (xs1 < xs0 || ys1 < ys0) return false;
        int bw = xs1 - xs0 + 1;
        int bh = ys1 - ys0 + 1;
        std::vector<uint8_t> col_ok(bw, 0);
        std::vector<int> col_cnt(bw, 0);
        for (int i = 0; i < bw; ++i) {
            int c = xs0 + i, cnt = 0;
            for (int r = ys0; r <= ys1; ++r) if (y[r * W + c] > 145) ++cnt;
            col_cnt[i] = cnt;
            col_ok[i] = (cnt >= 2) ? 1 : 0;
        }
        std::vector<WazeRun> runs;
        find_runs_1d(&col_ok[0], bw, 3, merge_gap, runs);
        if (runs.empty()) return false;

        int rx0 = -1, rx1 = -1;
        for (size_t k = 0; k < runs.size(); ++k) {
            int a = runs[k].s, b = runs[k].e;
            int mass = 0, min_r = bh, max_r = -1;
            for (int r = 0; r < bh; ++r) {
                const uint8_t* row = y + (ys0 + r) * W;
                bool any = false;
                for (int c = xs0 + a; c <= xs0 + b; ++c) {
                    if (row[c] > 155) { ++mass; any = true; }
                }
                if (any) {
                    if (r < min_r) min_r = r;
                    if (r > max_r) max_r = r;
                }
            }
            if (mass >= 55 && max_r >= min_r && (max_r - min_r + 1) >= 18) {
                rx0 = a; rx1 = b;
                break;
            }
        }
        if (rx0 < 0) return false;

        if ((rx1 - rx0 + 1) > max_icon_w) {
            std::vector<WazeRun> sruns;
            find_runs_1d(&col_ok[rx0], rx1 - rx0 + 1, 3, 4, sruns);
            if (!sruns.empty()) {
                rx1 = rx0 + sruns[0].e;
                if (sruns.size() >= 2 &&
                    (sruns[1].s - sruns[0].e) <= 11 &&
                    (sruns[1].e - sruns[1].s + 1) <= 16) {
                    rx1 = rx0 + sruns[1].e;
                }
            } else {
                rx1 = std::min(rx1, rx0 + max_icon_w - 1);
            }
        }

        int ix0 = xs0 + rx0;
        int ix1 = xs0 + rx1;

        std::vector<uint8_t> row_ok(bh, 0);
        for (int r = 0; r < bh; ++r) {
            const uint8_t* row = y + (ys0 + r) * W;
            int cnt = 0;
            for (int c = ix0; c <= ix1; ++c) if (row[c] > 145) ++cnt;
            row_ok[r] = (cnt >= 2) ? 1 : 0;
        }
        std::vector<WazeRun> rr;
        find_runs_1d(&row_ok[0], bh, 8, 10, rr);
        int iy0 = ys0, iy1 = ys1;
        if (!rr.empty()) {
            int best_idx = 0, best_mass = -1;
            for (size_t k = 0; k < rr.size(); ++k) {
                int m = 0;
                for (int r = rr[k].s; r <= rr[k].e; ++r) {
                    const uint8_t* row = y + (ys0 + r) * W;
                    for (int c = ix0; c <= ix1; ++c) if (row[c] > 155) ++m;
                }
                if (m > best_mass) { best_mass = m; best_idx = (int)k; }
            }
            iy0 = std::max(ys0, ys0 + rr[best_idx].s - 2);
            iy1 = std::min(ys1, ys0 + rr[best_idx].e + 2);
        }

        box.x0 = std::max(0, ix0 - 2);
        box.y0 = std::max(0, iy0);
        box.x1 = std::min(W - 1, ix1 + 2);
        box.y1 = std::min(H - 1, iy1);
        box.valid = true;
        return true;
    }

    static uint8_t classify_arrow_box(const uint8_t* y, int bx0, int by0, int bx1, int by1, float& out_ang) {
        out_ang = 0.0f;
        if (bx1 < bx0 || by1 < by0) return WAZE_ARROW_NONE;
        int iw = bx1 - bx0 + 1;
        int ih = by1 - by0 + 1;

        int total_on = 0;
        std::vector<uint8_t> r_ok(ih, 0);
        for (int r = 0; r < ih; ++r) {
            const uint8_t* row = y + (by0 + r) * W;
            int cnt = 0;
            for (int c = bx0; c <= bx1; ++c) if (row[c] > 155) ++cnt;
            total_on += cnt;
            r_ok[r] = (cnt >= 2) ? 1 : 0;
        }
        if (total_on < 55) return WAZE_ARROW_NONE;

        int vr0 = 0, vr1 = ih - 1;
        std::vector<WazeRun> rruns;
        find_runs_1d(&r_ok[0], ih, 8, 10, rruns);
        if (!rruns.empty()) {
            int best_k = 0, best_m = -1;
            for (size_t k = 0; k < rruns.size(); ++k) {
                int m = 0;
                for (int r = rruns[k].s; r <= rruns[k].e; ++r) {
                    const uint8_t* row = y + (by0 + r) * W;
                    for (int c = bx0; c <= bx1; ++c) if (row[c] > 155) ++m;
                }
                if (m > best_m) { best_m = m; best_k = (int)k; }
            }
            vr0 = rruns[best_k].s;
            vr1 = rruns[best_k].e;
        }

        int my0 = ih, my1 = -1, mx0 = iw, mx1 = -1;
        for (int r = vr0; r <= vr1; ++r) {
            const uint8_t* row = y + (by0 + r) * W;
            for (int c = 0; c < iw; ++c) {
                if (row[bx0 + c] > 155) {
                    if (r < my0) my0 = r;
                    if (r > my1) my1 = r;
                    if (c < mx0) mx0 = c;
                    if (c > mx1) mx1 = c;
                }
            }
        }
        if (my1 < my0 || mx1 < mx0) return WAZE_ARROW_NONE;
        int h = my1 - my0 + 1;
        int w = mx1 - mx0 + 1;
        if (h < 16 || w < 8) return WAZE_ARROW_NONE;
        float aspect = (float)w / (float)std::max(1, h);

        auto px = [&](int r, int c) -> bool { return y[(by0 + my0 + r) * W + (bx0 + mx0 + c)] > 155; };
        auto px_all = [&](int r, int c) -> bool { return y[(by0 + my0 + r) * W + (bx0 + mx0 + c)] > 95; };

        // 1. Checkered arrival flag
        double h_trans = 0.0;
        for (int r = 0; r < h; ++r) {
            int t = 0;
            for (int c = 0; c < w - 1; ++c) if (px(r, c) != px(r, c + 1)) ++t;
            h_trans += t;
        }
        h_trans /= h;
        double v_trans = 0.0;
        for (int c = 0; c < w; ++c) {
            int t = 0;
            for (int r = 0; r < h - 1; ++r) if (px(r, c) != px(r + 1, c)) ++t;
            v_trans += t;
        }
        v_trans /= w;
        if (h_trans >= 3.0 && v_trans >= 2.8 && aspect >= 0.72f && aspect <= 1.38f) {
            return WAZE_ARROW_ARRIVAL;
        }

        // 2. U-turn: two separated vertical legs in bottom 45%
        int b_start = (int)(h * 0.55f);
        int b_h = h - b_start;
        if (b_h > 0) {
            int leg_thr = std::max(4, (int)(b_h * 0.48f));
            std::vector<uint8_t> chits(w, 0);
            for (int c = 0; c < w; ++c) {
                int s = 0;
                for (int r = b_start; r < h; ++r) if (px(r, c)) ++s;
                chits[c] = (s > leg_thr) ? 1 : 0;
            }
            std::vector<WazeRun> legs;
            find_runs_1d(&chits[0], w, 2, 1, legs);
            if (legs.size() == 2) {
                int gap_w = legs[1].s - legs[0].e;
                auto mean_leg = [&](int c0, int c1) {
                    int s = 0, tot = b_h * (c1 - c0 + 1);
                    for (int r = b_start; r < h; ++r)
                        for (int c = c0; c <= c1; ++c) if (px(r, c)) ++s;
                    return tot ? (double)s / tot : 0.0;
                };
                int t_end = std::max(1, (int)(h * 0.30f));
                int t_s = 0, t_tot = t_end * w;
                for (int r = 0; r < t_end; ++r)
                    for (int c = 0; c < w; ++c) if (px(r, c)) ++t_s;
                double top_fill = t_tot ? (double)t_s / t_tot : 0.0;
                if (gap_w >= 6 && mean_leg(legs[0].s, legs[0].e) > 0.52 &&
                    mean_leg(legs[1].s, legs[1].e) > 0.52 && top_fill > 0.28) {
                    out_ang = 180.0f;
                    return WAZE_ARROW_UTURN;
                }
            }
        }

        // 3. Roundabout: circular ring (bright left + faded right arc) around digit
        if (aspect >= 0.72f && aspect <= 1.35f && h >= 30 && w >= 26) {
            auto edge_mean = [&](int r0, int r1, int c0, int c1) {
                int s = 0, tot = 0;
                for (int r = r0; r < r1; ++r)
                    for (int c = c0; c < c1; ++c) { if (px_all(r, c)) ++s; ++tot; }
                return tot ? (double)s / tot : 0.0;
            };
            double left_e  = edge_mean((int)(h * 0.25f), (int)(h * 0.80f), 0, std::max(3, (int)(w * 0.22f)));
            double right_e = edge_mean((int)(h * 0.25f), (int)(h * 0.80f), (int)(w * 0.78f), w);
            double top_e   = edge_mean(0, std::max(3, (int)(h * 0.22f)), (int)(w * 0.22f), (int)(w * 0.78f));
            double bot_e   = edge_mean((int)(h * 0.78f), h, (int)(w * 0.22f), (int)(w * 0.78f));
            double center  = edge_mean((int)(h * 0.32f), (int)(h * 0.72f), (int)(w * 0.30f), (int)(w * 0.70f));
            if (left_e > 0.16 && right_e > 0.16 && top_e > 0.16 && bot_e > 0.16 &&
                center >= 0.05 && center <= 0.62) {
                return WAZE_ARROW_ROUNDABOUT;
            }
        }

        // 4. Directional arrows
        if (aspect < 0.50f) return WAZE_ARROW_STRAIGHT;

        int bs0 = (int)(h * 0.68f);
        double stem_x = 0, stem_y = 0; int bcnt = 0;
        for (int r = bs0; r < h; ++r)
            for (int c = 0; c < w; ++c) if (px(r, c)) { stem_x += c; stem_y += r; ++bcnt; }

        int ts1 = std::max(1, (int)(h * 0.45f));
        double tip_x = 0, tip_y = 0; int tcnt = 0;
        for (int r = 0; r < ts1; ++r)
            for (int c = 0; c < w; ++c) if (px(r, c)) { tip_x += c; tip_y += r; ++tcnt; }

        if (bcnt == 0 || tcnt == 0) return WAZE_ARROW_UNKNOWN;
        stem_x /= bcnt; stem_y /= bcnt;
        tip_x  /= tcnt; tip_y  /= tcnt;

        float dx = (float)(tip_x - stem_x);
        float dy = (float)std::max(1.0, stem_y - tip_y);
        float angle = (float)(atan2(dx, dy) * 180.0 / M_PI);
        out_ang = angle;

        double right_reach = (w - 1) - stem_x;
        double left_reach = stem_x;
        if (fabsf(angle) < 16.0f) {
            if (right_reach > left_reach * 1.85 && aspect >= 0.62f) {
                out_ang = 75.0f;
                return WAZE_ARROW_RIGHT;
            }
            if (left_reach > right_reach * 1.85 && aspect >= 0.62f) {
                out_ang = -75.0f;
                return WAZE_ARROW_LEFT;
            }
            return WAZE_ARROW_STRAIGHT;
        }
        if (angle > 0.0f) {
            return (angle < 29.0f && aspect < 0.72f) ? WAZE_ARROW_SLIGHT_RIGHT : WAZE_ARROW_RIGHT;
        }
        return (angle > -29.0f && aspect < 0.72f) ? WAZE_ARROW_SLIGHT_LEFT : WAZE_ARROW_LEFT;
    }

    static uint8_t classify_lane_icon(const uint8_t* y, int x0, int y0, int x1, int y1, bool& active) {
        int bg_med = rect_median(y, x0, y0, x1, y1);
        int vis_thr = std::max(75, std::min(140, bg_med + 28));
        int br_thr  = std::max(175, bg_med + 100);
        int vis_cnt = 0, br_cnt = 0, max_v = 0;
        for (int r = y0; r <= y1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = x0; c <= x1; ++c) {
                uint8_t v = row[c];
                if (v > max_v) max_v = v;
                if (v > vis_thr) ++vis_cnt;
                if (v > br_thr) ++br_cnt;
            }
        }
        if (vis_cnt < 16) { active = false; return WAZE_LANE_EMPTY; }
        active = (max_v > 188 && ((double)br_cnt / std::max(1, vis_cnt)) > 0.22);
        int thr = active ? br_thr : vis_thr;

        int my0 = y1 + 1, my1 = -1, mx0 = x1 + 1, mx1 = -1;
        for (int r = y0; r <= y1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = x0; c <= x1; ++c) {
                if (row[c] > thr) {
                    if (r < my0) my0 = r;
                    if (r > my1) my1 = r;
                    if (c < mx0) mx0 = c;
                    if (c > mx1) mx1 = c;
                }
            }
        }
        if (my1 < my0 || mx1 < mx0) return WAZE_LANE_EMPTY;
        int h = my1 - my0 + 1;
        int w = mx1 - mx0 + 1;
        if (h < 10 || w < 4) return WAZE_LANE_EMPTY;

        // Check fork (two top peaks)
        auto has_fork = [&](int r0, int r1, int c0, int c1, int t) -> bool {
            int cw = c1 - c0 + 1;
            int te = r0 + std::max(1, (int)((r1 - r0 + 1) * 0.34f));
            std::vector<uint8_t> ch(cw, 0);
            for (int c = 0; c < cw; ++c) {
                for (int r = r0; r < te; ++r) {
                    if (y[r * W + c0 + c] > t) { ch[c] = 1; break; }
                }
            }
            std::vector<WazeRun> pk;
            find_runs_1d(&ch[0], cw, 2, 1, pk);
            return (pk.size() >= 2 && (pk[1].s - pk[0].e) >= 3);
        };
        if (w >= 14 && has_fork(my0, my1, mx0, mx1, thr)) return WAZE_LANE_FORK;
        if (active && w >= 12) {
            int vy0 = y1 + 1, vy1 = -1, vx0 = x1 + 1, vx1 = -1;
            for (int r = y0; r <= y1; ++r) {
                const uint8_t* row = y + r * W;
                for (int c = x0; c <= x1; ++c) {
                    if (row[c] > vis_thr) {
                        if (r < vy0) vy0 = r; if (r > vy1) vy1 = r;
                        if (c < vx0) vx0 = c; if (c > vx1) vx1 = c;
                    }
                }
            }
            if (vy1 >= vy0 && vx1 >= vx0 && has_fork(vy0, vy1, vx0, vx1, vis_thr))
                return WAZE_LANE_FORK;
        }

        double b_x = 0, t_x = 0; int bc = 0, tc = 0;
        int br0 = my0 + (int)(h * 0.65f);
        int tr1 = my0 + std::max(1, (int)(h * 0.42f));
        for (int r = br0; r <= my1; ++r)
            for (int c = mx0; c <= mx1; ++c) if (y[r * W + c] > thr) { b_x += (c - mx0); ++bc; }
        for (int r = my0; r < tr1; ++r)
            for (int c = mx0; c <= mx1; ++c) if (y[r * W + c] > thr) { t_x += (c - mx0); ++tc; }
        if (bc == 0 || tc == 0) return WAZE_LANE_STRAIGHT;
        double dx = (t_x / tc) - (b_x / bc);
        if (w <= 10 && fabs(dx) < 2.2) return WAZE_LANE_STRAIGHT;
        if (dx >= 2.2) return WAZE_LANE_RIGHT;
        if (dx <= -2.2) return WAZE_LANE_LEFT;
        return WAZE_LANE_STRAIGHT;
    }

    static int parse_lanes_strip(const uint8_t* y, int x0, int y0, int x1, int y1,
                                 WazeLaneInfo out[WAZE_FB_MAX_LANES]) {
        int sw = x1 - x0 + 1;
        int bg_med = rect_median(y, x0, y0, x1, y1);
        int vis_thr = std::max(75, std::min(140, bg_med + 28));
        std::vector<uint8_t> col_ok(sw, 0);
        for (int i = 0; i < sw; ++i) {
            int c = x0 + i, cnt = 0;
            for (int r = y0; r <= y1; ++r) if (y[r * W + c] > vis_thr) ++cnt;
            col_ok[i] = (cnt >= 2) ? 1 : 0;
        }
        std::vector<WazeRun> raw;
        find_runs_1d(&col_ok[0], sw, 3, 3, raw);

        std::vector<WazeRun> runs;
        for (size_t k = 0; k < raw.size(); ++k) {
            int w = raw[k].e - raw[k].s + 1;
            if (w <= 3) {
                int br = rect_count_gt(y, x0 + raw[k].s, y0, x0 + raw[k].e + 1, y1 + 1, 165);
                if (br < 12) continue;
            }
            if (w > 36) return 0;
            runs.push_back(raw[k]);
        }
        if (runs.size() < 2 || runs.size() > 6) return 0;
        if (runs[0].s < 20 && runs.back().e < (int)(sw * 0.45f)) return 0;

        int n = 0;
        for (size_t k = 0; k < runs.size() && n < WAZE_FB_MAX_LANES; ++k) {
            bool act = false;
            uint8_t shp = classify_lane_icon(y, x0 + runs[k].s, y0, x0 + runs[k].e, y1, act);
            if (shp != WAZE_LANE_EMPTY) {
                out[n].shape = shp;
                out[n].active = act ? 1 : 0;
                out[n].x0 = (int16_t)runs[k].s;
                out[n].x1 = (int16_t)runs[k].e;
                ++n;
            }
        }
        return (n >= 2) ? n : 0;
    }

    static bool detect_then_pill(const uint8_t* y, int x0, int x1, int py0, int py1, uint8_t& out_arrow) {
        out_arrow = WAZE_ARROW_NONE;
        int h = py1 - py0 + 1;
        if (h < 18 || h > 68) return false;
        int bx0 = x0 + 6, bx1 = x1 - 6;
        if (bx1 <= bx0) return false;
        int total = h * (bx1 - bx0 + 1);
        double bg_sum = 0.0, bg_sq = 0.0;
        int bg_cnt = 0;
        for (int r = py0; r <= py1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = bx0; c <= bx1; ++c) {
                if (row[c] < 130) { bg_sum += row[c]; ++bg_cnt; }
            }
        }
        if (bg_cnt < total * 0.72) return false;
        double bg_m = bg_sum / bg_cnt;
        for (int r = py0; r <= py1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = bx0; c <= bx1; ++c) {
                if (row[c] < 130) { double d = row[c] - bg_m; bg_sq += d * d; }
            }
        }
        if (sqrt(bg_sq / bg_cnt) > 14.0) return false;

        int bw = bx1 - bx0 + 1;
        int left_txt = rect_count_gt(y, bx0, py0, bx0 + std::min(110, bw / 2), py1 + 1, 140);
        int rx0 = bx0 + std::max(0, bw - 58);
        int right_ico = rect_count_gt(y, rx0, py0, bx1 + 1, py1 + 1, 140);
        if (left_txt < 28 || right_ico < 22) return false;

        float dummy = 0.0f;
        out_arrow = classify_arrow_box(y, rx0, py0, bx1, py1, dummy);
        return true;
    }


    static char match_glyph_10x14(const uint8_t* y, int x0, int y0, int x1, int y1,
                                  uint8_t thr, bool digits_only, float& out_iou) {
        out_iou = 0.0f;
        int my0 = y1 + 1, my1 = -1, mx0 = x1 + 1, mx1 = -1;
        for (int r = y0; r <= y1; ++r) {
            const uint8_t* row = y + r * W;
            for (int c = x0; c <= x1; ++c) {
                if (row[c] > thr) {
                    if (r < my0) my0 = r; if (r > my1) my1 = r;
                    if (c < mx0) mx0 = c; if (c > mx1) mx1 = c;
                }
            }
        }
        if (my1 < my0 || mx1 < mx0) return 0;
        int gh = my1 - my0 + 1;
        int gw = mx1 - mx0 + 1;
        if (gh < 4 || gw < 2) return 0;
        float asp = (float)gw / (float)gh;

        // Resample binary glyph mask to 10x14 packed uint16_t rows
        uint16_t bm[14];
        for (int tr = 0; tr < 14; ++tr) {
            uint16_t rv = 0;
            int sr = my0 + (tr * gh) / 14;
            if (sr > my1) sr = my1;
            const uint8_t* row = y + sr * W;
            for (int tc = 0; tc < 10; ++tc) {
                int sc = mx0 + (tc * gw) / 10;
                if (sc > mx1) sc = mx1;
                if (row[sc] > thr) rv |= (uint16_t)(1u << (9 - tc));
            }
            bm[tr] = rv;
        }

        char best_ch = 0;
        float best_sc = 0.0f;
        for (int k = 0; k < kWazeGlyphCount; ++k) {
            char ch = kWazeGlyphs[k].ch;
            if (digits_only && (ch < '1' || ch > '9')) continue;
            if (fabsf(asp - kWazeGlyphs[k].aspect) > 0.40f) continue;
            // Disambiguate '.' (short bottom dot) from '0'/'8'
            if (ch == '.' && gh > 10) continue;
            if (ch != '.' && gh < 10) continue;
            int inter = 0, uni = 0;
            for (int r = 0; r < 14; ++r) {
                uint16_t a = bm[r], b = kWazeGlyphs[k].rows[r];
                uint16_t i = a & b, u = a | b;
                while (i) { inter += (i & 1); i >>= 1; }
                while (u) { uni   += (u & 1); u >>= 1; }
            }
            float iou = uni ? (float)inter / (float)uni : 0.0f;
            if (iou > best_sc) { best_sc = iou; best_ch = ch; }
        }
        out_iou = best_sc;
        return (best_sc >= 0.48f) ? best_ch : 0;
    }

    static uint8_t parse_roundabout_exit(const uint8_t* y, const WazeBox& ib) {
        if (!ib.valid) return 0;
        int w = ib.x1 - ib.x0 + 1;
        int h = ib.y1 - ib.y0 + 1;
        int cx0 = ib.x0 + (int)(w * 0.28f);
        int cx1 = ib.x0 + (int)(w * 0.72f);
        int cy0 = ib.y0 + (int)(h * 0.28f);
        int cy1 = ib.y0 + (int)(h * 0.72f);
        if (cx1 <= cx0 || cy1 <= cy0) return 0;
        float iou = 0.0f;
        char ch = match_glyph_10x14(y, cx0, cy0, cx1, cy1, 155, true, iou);
        return (ch >= '1' && ch <= '9') ? (uint8_t)(ch - '0') : 0;
    }

    static void parse_distance_field(const uint8_t* y, const WazeBox& card, const WazeBox& ib,
                                     bool is_fs, uint16_t& out_dec, uint8_t& out_unit, char out_str[16]) {
        out_dec = 0; out_unit = 0; out_str[0] = '\0';
        if (!card.valid || !ib.valid) return;
        int dx0 = ib.x1 + 6;
        int dx1 = std::min(card.x1 - 6, dx0 + 210);
        int dy0 = is_fs ? std::max(card.y0 + 8, ib.y0 - 2) : 16;
        int dy1 = is_fs ? std::min(card.y0 + 90, ib.y1 + 4) : std::min(145, ib.y1 + 4);
        if (dx1 <= dx0 || dy1 <= dy0) return;

        int bh = dy1 - dy0 + 1;
        std::vector<uint8_t> rok(bh, 0);
        for (int r = 0; r < bh; ++r) {
            const uint8_t* row = y + (dy0 + r) * W;
            int cnt = 0;
            for (int c = dx0; c <= dx1; ++c) if (row[c] > 155) ++cnt;
            rok[r] = (cnt >= 2) ? 1 : 0;
        }
        std::vector<WazeRun> rr;
        find_runs_1d(&rok[0], bh, 12, 4, rr);
        if (rr.empty()) return;
        int ry0 = dy0 + rr[0].s;
        int ry1 = dy0 + rr[0].e;

        int bw = dx1 - dx0 + 1;
        std::vector<uint8_t> cok(bw, 0);
        for (int i = 0; i < bw; ++i) {
            int c = dx0 + i, cnt = 0;
            for (int r = ry0; r <= ry1; ++r) if (y[r * W + c] > 155) ++cnt;
            cok[i] = (cnt >= 1) ? 1 : 0;
        }
        std::vector<WazeRun> crs;
        find_runs_1d(&cok[0], bw, 2, 0, crs);
        if (crs.empty()) return;

        int pos = 0;
        for (size_t k = 0; k < crs.size() && pos < 14; ++k) {
            float iou = 0.0f;
            char ch = match_glyph_10x14(y, dx0 + crs[k].s, ry0, dx0 + crs[k].e, ry1, 155, false, iou);
            if (ch) out_str[pos++] = ch;
        }
        out_str[pos] = '\0';

        // Reject malformed/concatenated distance strings (e.g. "80m60m" on route preview).
        const char* p_m = strchr(out_str, 'm');
        if (p_m) {
            for (const char* q = p_m + 1; *q; ++q) {
                if (*q >= '0' && *q <= '9') {
                    out_str[0] = '\0';
                    return;
                }
            }
        }
        // Convert parsed string (e.g. "310m" / "3.2km") to Mazda HUD (dist_dec, dist_unit)
        bool is_km = (strchr(out_str, 'k') != NULL);
        bool is_m  = (!is_km && p_m != NULL);
        if (is_km || is_m) {
            double val = 0.0, frac = 0.1;
            bool in_frac = false, got_digit = false;
            for (int i = 0; out_str[i]; ++i) {
                char c = out_str[i];
                if (c >= '0' && c <= '9') {
                    got_digit = true;
                    if (!in_frac) val = val * 10.0 + (c - '0');
                    else { val += (c - '0') * frac; frac *= 0.1; }
                } else if (c == '.') {
                    in_frac = true;
                } else {
                    break;
                }
            }
            if (got_digit) {
                int d = (int)(val * 10.0 + 0.5);
                if (d < 0) d = 0;
                if (d > 65535) d = 65535;
                out_dec = (uint16_t)d;
                out_unit = is_km ? 3 : 1; // 3 = KM, 1 = M (matches hud_nav.h)
            }
        }
    }

    // Estimates roundabout exit angle in degrees from the rendered Waze map route
    // polyline (0 = straight up, +90 = right, -90 = left, +/-180 = U-turn).
    // Works for any roundabout (3..8 exits, day/night, fullscreen/dashboard).
    // Returns 0.0f when the route mask is absent or uncertain (HUD shows neutral glyph 43/55).
    static float estimate_roundabout_angle(const uint8_t* y, const uint8_t* u, const uint8_t* v,
                                           bool is_fs, bool is_night) {
        if (!y || !u || !v) return 0.0f;
        const int rx0 = is_fs ? 360 : 80;
        const int ry0 = is_fs ? 120 : 40;
        const int rx1 = is_fs ? 740 : 440;
        const int ry1 = is_fs ? 440 : 430;

        const int gw = (rx1 - rx0) / 2;
        const int gh = (ry1 - ry0) / 2;
        if (gw <= 16 || gh <= 16) return 0.0f;
        const int n = gw * gh;

        std::vector<uint8_t> mask(n, 0);
        for (int r = 0; r < gh; ++r) {
            const int sr = ry0 + r * 2;
            const uint8_t* yrow = y + sr * W;
            const uint8_t* urow = u + sr * (W / 2);
            const uint8_t* vrow = v + sr * (W / 2);
            uint8_t* mrow = &mask[r * gw];
            for (int c = 0; c < gw; ++c) {
                const int sc = rx0 + c * 2;
                const int uvx = sc >> 1;
                const int yv = yrow[sc];
                const int uv = urow[uvx];
                const int vv = vrow[uvx];
                if (is_night) {
                    // Calibrated Waze night cyan route line (~Y=173, U=175, V=38)
                    if (yv >= 135 && yv <= 215 && uv >= 155 && uv <= 198 && vv >= 18 && vv <= 62)
                        mrow[c] = 1;
                } else {
                    // Calibrated Waze day purple route line (~Y=74, U=206, V=156)
                    if (yv >= 45 && yv <= 115 && uv >= 185 && uv <= 228 && vv >= 135 && vv <= 178)
                        mrow[c] = 1;
                }
            }
        }

        // Largest 8-connected component (ignores stray cyan/purple UI dots & chevrons).
        std::vector<int32_t> labels(n, 0);
        std::vector<int32_t> queue;
        queue.reserve(1024);
        int32_t best_lbl = 0;
        int best_cnt = 0;
        int32_t cur_lbl = 0;
        for (int r = 0; r < gh; ++r) {
            for (int c = 0; c < gw; ++c) {
                int idx = r * gw + c;
                if (!mask[idx] || labels[idx]) continue;
                ++cur_lbl;
                queue.clear();
                labels[idx] = cur_lbl;
                queue.push_back(idx);
                size_t head = 0;
                while (head < queue.size()) {
                    int p = queue[head++];
                    int pr = p / gw;
                    int pc = p - pr * gw;
                    for (int dr = -1; dr <= 1; ++dr) {
                        int nr = pr + dr;
                        if (nr < 0 || nr >= gh) continue;
                        for (int dc = -1; dc <= 1; ++dc) {
                            if (dr == 0 && dc == 0) continue;
                            int nc = pc + dc;
                            if (nc < 0 || nc >= gw) continue;
                            int ni = nr * gw + nc;
                            if (mask[ni] && !labels[ni]) {
                                labels[ni] = cur_lbl;
                                queue.push_back(ni);
                            }
                        }
                    }
                }
                if ((int)queue.size() > best_cnt) {
                    best_cnt = (int)queue.size();
                    best_lbl = cur_lbl;
                }
            }
        }
        if (best_cnt < 40 || best_lbl == 0) return 0.0f;

        int ymax = -1;
        for (int r = 0; r < gh; ++r) {
            const int32_t* lrow = &labels[r * gw];
            for (int c = 0; c < gw; ++c) {
                if (lrow[c] == best_lbl && r > ymax) ymax = r;
            }
        }
        if (ymax < 0) return 0.0f;

        // BFS geodesic distance along the route polyline starting from its bottom rows.
        std::vector<int32_t> dist(n, -1);
        queue.clear();
        for (int r = std::max(0, ymax - 4); r <= ymax; ++r) {
            const int32_t* lrow = &labels[r * gw];
            for (int c = 0; c < gw; ++c) {
                if (lrow[c] == best_lbl) {
                    int idx = r * gw + c;
                    dist[idx] = 0;
                    queue.push_back(idx);
                }
            }
        }
        if (queue.empty()) return 0.0f;

        int dmax = 0;
        size_t head = 0;
        while (head < queue.size()) {
            int p = queue[head++];
            int cd = dist[p];
            if (cd > dmax) dmax = cd;
            int pr = p / gw;
            int pc = p - pr * gw;
            for (int dr = -1; dr <= 1; ++dr) {
                int nr = pr + dr;
                if (nr < 0 || nr >= gh) continue;
                for (int dc = -1; dc <= 1; ++dc) {
                    if (dr == 0 && dc == 0) continue;
                    int nc = pc + dc;
                    if (nc < 0 || nc >= gw) continue;
                    int ni = nr * gw + nc;
                    if (labels[ni] == best_lbl && dist[ni] == -1) {
                        dist[ni] = cd + 1;
                        queue.push_back(ni);
                    }
                }
            }
        }
        if (dmax < 15) return 0.0f;

        const int d1_lo = (int)(dmax * 0.60f);
        const int d1_hi = (int)(dmax * 0.78f);
        const int d2_lo = (int)(dmax * 0.85f);
        double x1 = 0.0, y1 = 0.0, x2 = 0.0, y2 = 0.0;
        int n1 = 0, n2 = 0;
        for (int r = 0; r < gh; ++r) {
            const int32_t* drow = &dist[r * gw];
            for (int c = 0; c < gw; ++c) {
                int d = drow[c];
                if (d < 0) continue;
                if (d >= d1_lo && d <= d1_hi) { x1 += c; y1 += r; ++n1; }
                if (d >= d2_lo)                { x2 += c; y2 += r; ++n2; }
            }
        }
        if (n1 < 5 || n2 < 5) return 0.0f;

        double dx = (x2 / n2) - (x1 / n1);
        double dy = (y1 / n1) - (y2 / n2); // screen-up is positive
        return (float)(atan2(dx, dy) * 180.0 / M_PI);
    }

    static WazeParseResult analyze(const uint8_t* y, const uint8_t* u = nullptr, const uint8_t* v = nullptr) {
        WazeParseResult res;
        uint8_t boot = is_boot_or_black(y);
        if (boot) { res.mode = boot; return res; }

        int bx0, y0, bx1, y1, core_y1;
        if (detect_fullscreen_card(y, bx0, y0, bx1, y1, core_y1, u, v)) {
            res.mode = WAZE_MODE_FULLSCREEN;
            res.theme_night = (rect_mean(y, 460, 180, 780, 420) < 90.0) ? 1 : 0;
            res.toolbar_shift = (y0 > 45) ? 1 : 0;
            res.card_box.x0 = bx0; res.card_box.y0 = y0; res.card_box.x1 = bx1; res.card_box.y1 = y1; res.card_box.valid = true;
            res.core_h = core_y1 - y0 + 1;

            if (res.core_h >= 60) {
                int iy0 = y0 + 18;
                int iy1 = std::min(core_y1 - 6, y0 + 90);
                int tx1 = std::min(bx1 - 40, bx0 + 180);
                int th = iy1 - iy0 + 1;
                if (th > 0 && tx1 > bx0 + 18) {
                    std::vector<uint8_t> rok(th, 0);
                    for (int r = 0; r < th; ++r) {
                        const uint8_t* row = y + (iy0 + r) * W;
                        int cnt = 0;
                        for (int c = bx0 + 18; c <= tx1; ++c) if (row[c] > 155) ++cnt;
                        rok[r] = (cnt >= 6) ? 1 : 0;
                    }
                    std::vector<WazeRun> tr;
                    find_runs_1d(&rok[0], th, 14, 10, tr);
                    if (!tr.empty()) {
                        iy1 = std::min(iy1, iy0 + tr[0].e + 2);
                        iy0 = std::max(y0 + 12, iy0 + tr[0].s - 2);
                    }
                }
                if (find_icon_box_in_band(y, bx0 + 18, std::min(bx1 - 40, bx0 + 135), iy0, iy1, 76, 11, res.icon_box)) {
                    res.arrow = classify_arrow_box(y, res.icon_box.x0, res.icon_box.y0, res.icon_box.x1, res.icon_box.y1, res.angle_deg);
                    parse_distance_field(y, res.card_box, res.icon_box, true, res.dist_dec, res.dist_unit, res.dist_str);
                    if (res.arrow == WAZE_ARROW_ROUNDABOUT) {
                        res.roundabout_exit = parse_roundabout_exit(y, res.icon_box);
                        res.angle_deg = estimate_roundabout_angle(y, u, v, true, res.theme_night != 0);
                    }
                }
            }

            if ((y1 - core_y1) >= 20) {
                uint8_t ta = WAZE_ARROW_NONE;
                if (detect_then_pill(y, bx0, bx1, core_y1 + 2, y1, ta)) {
                    res.has_then = 1;
                    res.then_arrow = ta;
                }
            }

            if (res.core_h >= 158) {
                int sy0 = std::max(y0 + 100, core_y1 - 54);
                int sy1 = core_y1 - 4;
                if (sy1 - sy0 >= 20) {
                    int sh = sy1 - sy0 + 1;
                    std::vector<uint8_t> rok(sh, 0);
                    for (int r = 0; r < sh; ++r) {
                        const uint8_t* row = y + (sy0 + r) * W;
                        int cnt = 0;
                        for (int c = bx0 + 12; c <= bx1 - 12; ++c) if (row[c] > 75) ++cnt;
                        rok[r] = (cnt >= 5) ? 1 : 0;
                    }
                    std::vector<WazeRun> lruns;
                    find_runs_1d(&rok[0], sh, 14, 4, lruns);
                    if (!lruns.empty()) {
                        int ly0 = sy0 + lruns.back().s;
                        int ly1 = sy0 + lruns.back().e;
                        int nl = parse_lanes_strip(y, bx0 + 12, ly0, bx1 - 12, ly1, res.lanes);
                        if (nl > 0) {
                            res.lane_count = (uint8_t)nl;
                            res.lane_box.x0 = bx0 + 12; res.lane_box.y0 = ly0;
                            res.lane_box.x1 = bx1 - 12; res.lane_box.y1 = ly1;
                            res.lane_box.valid = true;
                        }
                    }
                }
            }
            return res;
        }

        bool active = false;
        if (detect_dashboard_card(y, active, u, v)) {
            res.theme_night = (rect_mean(y, 100, 100, 420, 380) < 90.0) ? 1 : 0;
            res.card_box.x0 = 458; res.card_box.y0 = 12; res.card_box.x1 = 785; res.card_box.y1 = 220; res.card_box.valid = true;
            if (active) {
                const int ly0 = 20, ly1 = 145, lh = ly1 - ly0;
                std::vector<uint8_t> rok(lh, 0);
                for (int r = 0; r < lh; ++r) {
                    const uint8_t* row = y + (ly0 + r) * W;
                    int cnt = 0;
                    for (int c = 462; c < 526; ++c) if (row[c] > 145) ++cnt;
                    rok[r] = (cnt >= 3) ? 1 : 0;
                }
                std::vector<WazeRun> ir;
                find_runs_1d(&rok[0], lh, 14, 12, ir);
                int sy0 = 22, sy1 = 138;
                if (!ir.empty()) {
                    int chosen_k = 0;
                    for (size_t k = 0; k < ir.size(); ++k) {
                        if ((ir[k].e - ir[k].s + 1) >= 28) { chosen_k = (int)k; break; }
                    }
                    sy0 = std::max(18, ly0 + ir[chosen_k].s - 4);
                    sy1 = std::min(148, ly0 + ir[chosen_k].e + 4);
                }
                if (find_icon_box_in_band(y, 460, 560, sy0, sy1, 72, 11, res.icon_box)) {
                    res.arrow = classify_arrow_box(y, res.icon_box.x0, res.icon_box.y0, res.icon_box.x1, res.icon_box.y1, res.angle_deg);
                    parse_distance_field(y, res.card_box, res.icon_box, false, res.dist_dec, res.dist_unit, res.dist_str);
                    if (res.arrow == WAZE_ARROW_ROUNDABOUT) {
                        res.roundabout_exit = parse_roundabout_exit(y, res.icon_box);
                        res.angle_deg = estimate_roundabout_angle(y, u, v, false, res.theme_night != 0);
                    }
                }

                int med = rect_median(y, 468, 172, 772, 214);
                int thr = std::max(95, med + 28);
                if (rect_count_gt(y, 468, 172, 772, 214, (uint8_t)thr) > 45) {
                    uint8_t ta = WAZE_ARROW_NONE;
                    if (detect_then_pill(y, 458, 785, 168, 212, ta)) {
                        res.has_then = 1;
                        res.then_arrow = ta;
                    } else {
                        int nl = parse_lanes_strip(y, 468, 172, 772, 214, res.lanes);
                        if (nl > 0) {
                            res.lane_count = (uint8_t)nl;
                            res.lane_box.x0 = 468; res.lane_box.y0 = 172;
                            res.lane_box.x1 = 772; res.lane_box.y1 = 214;
                            res.lane_box.valid = true;
                        }
                    }
                }
                // Expanded iOS/CarPlay Dashboard lane card (when active, card grows down to y~316
                // with a uniform grey lane strip at y=256..306 and compact music bar below y=326).
                if (res.lane_count == 0 && !res.has_then) {
                    int emed = rect_median(y, 468, 256, 772, 306);
                    double estd = rect_std(y, 468, 256, 772, 306);
                    if (emed >= 45 && emed <= 115 && estd < 40.0 &&
                        rect_count_gt(y, 468, 256, 772, 306, (uint8_t)(emed + 28)) > 45) {
                        int nl = parse_lanes_strip(y, 468, 260, 772, 304, res.lanes);
                        if (nl > 0) {
                            res.lane_count = (uint8_t)nl;
                            res.lane_box.x0 = 468; res.lane_box.y0 = 260;
                            res.lane_box.x1 = 772; res.lane_box.y1 = 304;
                            res.lane_box.valid = true;
                        }
                    }
                }
            }
            res.mode = (active && res.arrow != WAZE_ARROW_NONE) ? WAZE_MODE_DASH_ROUTE : WAZE_MODE_DASH_IDLE;
            return res;
        }

        res.mode = WAZE_MODE_OTHER;
        return res;
    }
};

#endif // WAZE_FB_PARSER_H
