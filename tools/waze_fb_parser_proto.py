#!/usr/bin/env python3
"""
Host prototype (v10) for Mazda Connect 1 (CMU150) Waze CarPlay /dev/fb1 parser.

Operates ONLY on the luminance (Y) channel (0..255), matching direct UYVY422
reads from /dev/fb1 on the CMU without any RGB conversion.

Usage:
    python3 tools/waze_fb_parser_proto.py [png_dir] [out_dir]
"""
import glob
import json
import math
import os
import sys
from collections import Counter

import numpy as np
from PIL import Image, ImageDraw


def to_luma(img_rgb: np.ndarray) -> np.ndarray:
    """Approximate BT.601 Y channel (matches UYVY422 luma bytes)."""
    r = img_rgb[:, :, 0].astype(np.float32)
    g = img_rgb[:, :, 1].astype(np.float32)
    b = img_rgb[:, :, 2].astype(np.float32)
    return (0.299 * r + 0.587 * g + 0.114 * b).astype(np.uint8)


def find_runs_1d(arr_bool: np.ndarray, min_len: int = 1, max_gap: int = 0):
    """Return list of (start, end_inclusive) contiguous True runs."""
    idx = np.where(arr_bool)[0]
    if len(idx) == 0:
        return []
    runs = []
    s = int(idx[0])
    p = int(idx[0])
    for v in idx[1:]:
        v = int(v)
        if v - p <= max_gap + 1:
            p = v
        else:
            if p - s + 1 >= min_len:
                runs.append((s, p))
            s = v
            p = v
    if p - s + 1 >= min_len:
        runs.append((s, p))
    return runs


def is_boot_or_black(y: np.ndarray) -> str | None:
    if y.mean() < 12.0:
        return "black_screen"
    border = np.concatenate([y[0:20, :].ravel(), y[460:480, :].ravel()])
    if border.mean() < 12.0 and y[120:360, 240:560].max() > 150:
        return "mazda_logo"
    return None


def detect_fullscreen_card(y: np.ndarray):
    """
    Detect Waze Fullscreen top-left pure-black turn card (x=[82..475], y=[0..275]).
    Handles day/night themes, +80px toolbar shift, and snaps BOTH top_y0 and
    ext_y1 cleanly to the exact card edges.
    """
    x0, x1 = 91, 449
    roi = y[0:275, x0:x1]
    black_cov = (roi < 22).mean(axis=1)
    runs = find_runs_1d(black_cov > 0.68, min_len=36, max_gap=22)
    if not runs:
        return None
    cy0, cy1 = runs[0]

    core = y[cy0 : cy1 + 1, 82:475]
    col_cov = (core < 25).mean(axis=0)
    cxs = find_runs_1d(col_cov > 0.45, min_len=240, max_gap=18)
    if cxs:
        bx0, bx1 = 82 + cxs[0][0], 82 + cxs[0][1]
    else:
        bx0, bx1 = x0, x1

    top_y0 = cy0
    limit_top = max(4, cy0 - 65)
    while top_y0 > limit_top:
        prev_row = y[top_y0 - 1, bx0 + 24 : bx1 - 24]
        if (prev_row < 16).mean() >= 0.35:
            if top_y0 - 1 < 8:
                break
            top_y0 -= 1
        else:
            break

    # Expand DOWNWARD to catch lane strip & slightly lighter 'потім' pill (Y < 60)
    ext_y1 = cy1
    while ext_y1 + 1 < min(480, cy1 + 64):
        row = y[ext_y1 + 1, bx0 + 10 : bx1 - 10]
        if (row < 60).mean() > 0.72:
            ext_y1 += 1
        else:
            break

    return (int(bx0), int(top_y0), int(bx1), int(ext_y1), int(cy1))


def detect_dashboard_card(y: np.ndarray):
    """
    Detect CarPlay Dashboard right-side navigation widget (x=[455..790], y=[10..230]).
    Supports BOTH day and night themes; rejects backup camera cleanly.
    """
    gap = y[40:440, 440:455]
    hgap = y[222:234, 465:775]
    top_r = y[20:215, 465:775]
    bot_r = y[240:455, 465:775]
    left_map = y[100:380, 100:420]
    if (
        top_r.mean() < 105
        and bot_r.mean() < 105
        and hgap.mean() < 115
        and top_r.std() < 65
        and gap.std() < 45
        and left_map.mean() > 28
    ):
        bright = (y[25:195, 470:765] > 180).sum()
        return (458, 12, 785, 220, int(bright > 600))
    return None


def find_icon_box_in_band(y: np.ndarray, x_scan0: int, x_scan1: int, y_scan0: int, y_scan1: int,
                          max_icon_w: int = 80, merge_gap: int = 11):
    """
    Dynamically isolate the leftmost maneuver icon in a card row WITHOUT
    ever clipping into the distance digits to its right.
    """
    band = y[y_scan0 : y_scan1 + 1, x_scan0 : x_scan1 + 1]
    if band.size == 0:
        return None
    col_cnt = (band > 145).sum(axis=0)
    runs = find_runs_1d(col_cnt >= 2, min_len=3, max_gap=merge_gap)
    if not runs:
        return None

    # First run with meaningful vertical mass & height is the icon (skip tiny border artifacts)
    chosen = None
    for rx0, rx1 in runs:
        sub = band[:, rx0 : rx1 + 1]
        mask_s = sub > 155
        if mask_s.sum() >= 55:
            ys_s = np.where(mask_s.any(axis=1))[0]
            if len(ys_s) > 0 and (int(ys_s[-1]) - int(ys_s[0]) + 1) >= 18:
                chosen = (rx0, rx1)
                break
    if chosen is None:
        return None

    rx0, rx1 = chosen
    # Safety cap if something bizarre merged with distance
    if (rx1 - rx0 + 1) > max_icon_w:
        # Retry with tighter gap so icon splits from distance
        sub_runs = find_runs_1d(col_cnt[rx0 : rx1 + 1] >= 2, min_len=3, max_gap=4)
        if sub_runs:
            rx1 = rx0 + sub_runs[0][1]
            # If roundabout right arc got separated by <= 10px, keep it if next piece is tiny
            if len(sub_runs) >= 2 and (sub_runs[1][0] - sub_runs[0][1]) <= 11 and (sub_runs[1][1] - sub_runs[1][0] + 1) <= 16:
                rx1 = rx0 + sub_runs[1][1]
        else:
            rx1 = min(rx1, rx0 + max_icon_w - 1)

    ix0 = x_scan0 + rx0
    ix1 = x_scan0 + rx1

    # Tighten Y tightly around the icon's primary vertical band
    col_slice = y[y_scan0 : y_scan1 + 1, ix0 : ix1 + 1]
    rc = (col_slice > 145).sum(axis=1)
    rr = find_runs_1d(rc >= 2, min_len=8, max_gap=10)
    if rr:
        best_r = max(rr, key=lambda r: int((col_slice[r[0] : r[1] + 1, :] > 155).sum()))
        iy0 = max(y_scan0, y_scan0 + best_r[0] - 2)
        iy1 = min(y_scan1, y_scan0 + best_r[1] + 2)
    else:
        iy0, iy1 = y_scan0, y_scan1

    return (max(0, ix0 - 2), max(0, iy0), min(799, ix1 + 2), min(479, iy1))


def classify_arrow(icon_y: np.ndarray) -> tuple[str, float]:
    """
    Classify a monochrome white Waze maneuver icon on dark background
    using pure geometry (zero ML / zero font dependencies).
    Returns (label, angle_deg).
    """
    if icon_y.size == 0:
        return ("NONE", 0.0)
    mask = icon_y > 155
    if int(mask.sum()) < 55:
        return ("NONE", 0.0)

    r_runs = find_runs_1d(mask.sum(axis=1) >= 2, min_len=8, max_gap=10)
    if r_runs:
        best_r = max(r_runs, key=lambda r: int(mask[r[0] : r[1] + 1, :].sum()))
        sub_mask = np.zeros_like(mask)
        sub_mask[best_r[0] : best_r[1] + 1, :] = mask[best_r[0] : best_r[1] + 1, :]
        mask = sub_mask
    ys, xs = np.where(mask)
    if len(ys) == 0:
        return ("NONE", 0.0)
    my0, my1 = int(ys.min()), int(ys.max())
    mx0, mx1 = int(xs.min()), int(xs.max())
    h = my1 - my0 + 1
    w = mx1 - mx0 + 1
    if h < 16 or w < 8:
        return ("NONE", 0.0)
    sub = mask[my0 : my1 + 1, mx0 : mx1 + 1]
    sub_all = (icon_y[my0 : my1 + 1, mx0 : mx1 + 1] > 95)
    aspect = w / max(1.0, h)

    # 1. Checkered arrival flag: high alternating edge transitions in both X and Y
    h_trans = np.abs(np.diff(sub.astype(np.int8), axis=1)).sum(axis=1).mean()
    v_trans = np.abs(np.diff(sub.astype(np.int8), axis=0)).sum(axis=0).mean()
    if h_trans >= 3.0 and v_trans >= 2.8 and (0.72 <= aspect <= 1.38):
        return ("ARRIVAL", 0.0)

    # 2. U-turn check: bottom 45% has two clearly separated vertical legs
    bot = sub[int(h * 0.55) :, :]
    col_hits = bot.sum(axis=0) > max(4, int(bot.shape[0] * 0.48))
    leg_runs = find_runs_1d(col_hits, min_len=2, max_gap=1)
    if len(leg_runs) == 2:
        gap_w = leg_runs[1][0] - leg_runs[0][1]
        leg_h_l = bot[:, leg_runs[0][0] : leg_runs[0][1] + 1].mean()
        leg_h_r = bot[:, leg_runs[1][0] : leg_runs[1][1] + 1].mean()
        top_fill = sub[0 : int(h * 0.30), :].mean()
        if gap_w >= 6 and leg_h_l > 0.52 and leg_h_r > 0.52 and top_fill > 0.28:
            return ("UTURN", 180.0)

    # 3. Roundabout check (Waze style): circular ring (bright left + faded right arc)
    # around a centered exit digit. Use sub_all (Y > 95) so faded arc counts too.
    if 0.72 <= aspect <= 1.35 and h >= 30 and w >= 26:
        left_edge = sub_all[int(h * 0.25) : int(h * 0.80), 0 : max(3, int(w * 0.22))].mean()
        right_edge = sub_all[int(h * 0.25) : int(h * 0.80), int(w * 0.78) :].mean()
        top_edge = sub_all[0 : max(3, int(h * 0.22)), int(w * 0.22) : int(w * 0.78)].mean()
        bot_edge = sub_all[int(h * 0.78) :, int(w * 0.22) : int(w * 0.78)].mean()
        center = sub_all[int(h * 0.32) : int(h * 0.72), int(w * 0.30) : int(w * 0.70)].mean()
        if (
            left_edge > 0.16
            and right_edge > 0.16
            and top_edge > 0.16
            and bot_edge > 0.16
            and 0.05 <= center <= 0.62
        ):
            return ("ROUNDABOUT", 0.0)

    # 4. Directional arrow: straight vs slight/fork vs left/right turn
    if aspect < 0.50:
        return ("STRAIGHT", 0.0)

    bot_slice = sub[int(h * 0.68) :, :]
    bys, bxs = np.where(bot_slice)
    top_slice = sub[0 : max(1, int(h * 0.45)), :]
    tys, txs = np.where(top_slice)
    if len(bxs) == 0 or len(txs) == 0:
        return ("UNKNOWN", 0.0)

    stem_x = float(bxs.mean())
    stem_y = float(int(h * 0.68) + bys.mean())
    tip_x = float(txs.mean())
    tip_y = float(tys.mean())

    dx = tip_x - stem_x
    dy = max(1.0, stem_y - tip_y)
    angle = math.degrees(math.atan2(dx, dy))

    right_reach = (w - 1) - stem_x
    left_reach = stem_x
    if abs(angle) < 16.0:
        # Pure straight arrow has very balanced reach around stem & narrow width
        if right_reach > left_reach * 1.85 and aspect >= 0.62:
            return ("RIGHT", 75.0)
        if left_reach > right_reach * 1.85 and aspect >= 0.62:
            return ("LEFT", -75.0)
        return ("STRAIGHT", angle)
    if angle > 0:
        # Keep-right / slight-right (tall Y-fork/diagonal arrow) vs full 90° right turn
        if angle < 29.0 and aspect < 0.72:
            return ("SLIGHT_RIGHT", angle)
        return ("RIGHT", angle)
    if angle > -29.0 and aspect < 0.72:
        return ("SLIGHT_LEFT", angle)
    return ("LEFT", angle)


def classify_lane_icon(lane_y: np.ndarray) -> tuple[str, bool]:
    bg_med = float(np.median(lane_y))
    vis_thr = max(75, min(140, int(bg_med + 28)))
    vis = lane_y > vis_thr
    if vis.sum() < 16:
        return ("EMPTY", False)
    bright = lane_y > max(175, int(bg_med + 100))
    active = bool(lane_y.max() > 188 and (bright.sum() / max(1, vis.sum())) > 0.22)

    mask = bright if active else vis
    ys, xs = np.where(mask)
    if len(ys) == 0:
        return ("EMPTY", active)
    sub = mask[ys.min() : ys.max() + 1, xs.min() : xs.max() + 1]
    h, w = sub.shape
    if h < 10 or w < 4:
        return ("EMPTY", active)

    top = sub[0 : max(1, int(h * 0.34)), :]
    col_hits = top.sum(axis=0) > 0
    peaks = find_runs_1d(col_hits, min_len=2, max_gap=1)
    if len(peaks) >= 2 and (peaks[1][0] - peaks[0][1]) >= 3 and w >= 14:
        return ("FORK", active)

    # Also detect a combined straight+turn arrow where one branch is dimmer (vis vs bright)
    if active and w >= 12:
        v_ys, v_xs = np.where(vis)
        vsub = vis[v_ys.min() : v_ys.max() + 1, v_xs.min() : v_xs.max() + 1]
        vtop = vsub[0 : max(1, int(vsub.shape[0] * 0.34)), :]
        vpeaks = find_runs_1d(vtop.sum(axis=0) > 0, min_len=2, max_gap=1)
        if len(vpeaks) >= 2 and (vpeaks[1][0] - vpeaks[0][1]) >= 3:
            return ("FORK", active)

    bot_xs = np.where(sub[int(h * 0.65) :, :])[1]
    top_xs = np.where(sub[0 : max(1, int(h * 0.42)), :])[1]
    if len(bot_xs) == 0 or len(top_xs) == 0:
        return ("STRAIGHT", active)
    dx = float(top_xs.mean() - bot_xs.mean())
    if w <= 10 and abs(dx) < 2.2:
        return ("STRAIGHT", active)
    if dx >= 2.2:
        return ("RIGHT", active)
    if dx <= -2.2:
        return ("LEFT", active)
    return ("STRAIGHT", active)


def parse_lanes_strip(strip_y: np.ndarray):
    """
    Split a lane guidance horizontal band into individual lane icons.
    Uses adaptive background threshold (median + 28) so BOTH pure-black
    FS cards and tinted Dashboard blur widgets parse identically.
    Rejects street-name text rows and ignores thin divider ticks.
    """
    strip_w = strip_y.shape[1]
    bg_med = float(np.median(strip_y))
    vis_thr = max(75, min(140, int(bg_med + 28)))
    col_counts = (strip_y > vis_thr).sum(axis=0)
    raw_runs = find_runs_1d(col_counts >= 2, min_len=3, max_gap=3)

    # Filter out thin vertical lane-divider ticks (width <= 3)
    runs = []
    for lx0, lx1 in raw_runs:
        w = lx1 - lx0 + 1
        icon = strip_y[:, lx0 : lx1 + 1]
        if w <= 3 and (icon > 165).sum() < 12:
            continue
        runs.append((lx0, lx1))

    if any((lx1 - lx0 + 1) > 36 for lx0, lx1 in runs):
        return []
    if len(runs) > 6 or len(runs) < 2:
        return []

    # Reject left-aligned 2nd line of wrapped street name
    if runs[0][0] < 20 and runs[-1][1] < int(strip_w * 0.45):
        return []

    lanes = []
    for lx0, lx1 in runs:
        icon = strip_y[:, lx0 : lx1 + 1]
        lbl, active = classify_lane_icon(icon)
        if lbl != "EMPTY":
            lanes.append({"shape": lbl, "active": active, "x0": lx0, "x1": lx1})

    if len(lanes) < 2:
        return []
    return lanes


def detect_then_pill(y: np.ndarray, x0: int, x1: int, pill_y0: int, pill_y1: int):
    """
    Detect a real Waze 'потім' secondary-maneuver pill bar right below the main card.
    Requires a uniform dark background, small white 'потім' label on the left,
    and a small white arrow on the right (never matches bright map labels).
    """
    h = pill_y1 - pill_y0 + 1
    if h < 18 or h > 68:
        return (False, None)
    bar = y[pill_y0 : pill_y1 + 1, x0 + 6 : x1 - 6]
    if bar.size == 0:
        return (False, None)
    # Uniform dark-grey pill bar (typical mean Y 20..78, low bg variance)
    bg_vals = bar[bar < 130]
    if bg_vals.size < bar.size * 0.72:
        return (False, None)
    if float(bg_vals.std()) > 14.0:
        return (False, None)

    left_txt = bar[:, 0 : min(110, bar.shape[1] // 2)]
    right_ico = bar[:, max(0, bar.shape[1] - 58) :]
    if (left_txt > 140).sum() < 28 or (right_ico > 140).sum() < 22:
        return (False, None)

    then_arrow, _ = classify_arrow(right_ico)
    return (True, then_arrow)


def analyze_frame(y: np.ndarray):
    boot = is_boot_or_black(y)
    if boot:
        return {"mode": boot}

    fb = detect_fullscreen_card(y)
    if fb is not None:
        x0, y0, x1, y1, core_y1 = fb
        card_h = y1 - y0 + 1
        card_core_h = core_y1 - y0 + 1
        theme = "night" if y[180:420, 460:780].mean() < 90 else "day"

        arrow_lbl, arrow_ang = ("NONE", 0.0)
        icon_box = None
        if card_core_h >= 60:
            iy0 = y0 + 18
            iy1 = min(core_y1 - 6, y0 + 90)
            # Keep vertical scan strictly inside the top icon+distance row (exclude street name below)
            top_row = y[iy0 : iy1 + 1, x0 + 18 : min(x1 - 40, x0 + 180)]
            tr_cnt = (top_row > 155).sum(axis=1)
            tr_runs = find_runs_1d(tr_cnt >= 6, min_len=14, max_gap=10)
            if tr_runs:
                iy1 = min(iy1, iy0 + tr_runs[0][1] + 2)
                iy0 = max(y0 + 12, iy0 + tr_runs[0][0] - 2)
            icon_box = find_icon_box_in_band(y, x0 + 18, min(x1 - 40, x0 + 135), iy0, iy1, max_icon_w=76, merge_gap=11)
            if icon_box:
                arrow_lbl, arrow_ang = classify_arrow(
                    y[icon_box[1] : icon_box[3] + 1, icon_box[0] : icon_box[2] + 1]
                )
        else:
            arrow_lbl = "ARRIVAL_TEXT_ONLY"

        has_then = False
        then_arrow = None
        if (y1 - core_y1) >= 20:
            has_then, then_arrow = detect_then_pill(y, x0, x1, core_y1 + 2, y1)

        # Lane strip scan: bottom band of FS card core
        lanes = []
        lane_box = None
        if card_core_h >= 158:
            scan_y0 = max(y0 + 100, core_y1 - 54)
            scan_y1 = core_y1 - 4
            if scan_y1 - scan_y0 >= 20:
                lower = y[scan_y0 : scan_y1 + 1, x0 + 12 : x1 - 12]
                lrow = (lower > 75).sum(axis=1)
                lruns = find_runs_1d(lrow >= 5, min_len=14, max_gap=4)
                if lruns:
                    ly0, ly1 = lruns[-1]
                    # Reject rows immediately glued to text (street name has much wider coverage)
                    strip = lower[ly0 : ly1 + 1, :]
                    cand = parse_lanes_strip(strip)
                    if cand:
                        lane_box = (x0 + 12, scan_y0 + ly0, x1 - 12, scan_y0 + ly1)
                        lanes = cand

        return {
            "mode": "waze_fs",
            "theme": theme,
            "toolbar_shift": bool(y0 > 45),
            "card_box": [x0, y0, x1, y1],
            "card_h": card_h,
            "core_h": card_core_h,
            "icon_box": list(icon_box) if icon_box else None,
            "arrow": arrow_lbl,
            "angle_deg": round(arrow_ang, 1),
            "lane_box": list(lane_box) if lane_box else None,
            "lanes": lanes,
            "has_then": has_then,
            "then_arrow": then_arrow,
        }

    db = detect_dashboard_card(y)
    if db is not None:
        x0, y0, x1, y1, active = db
        theme = "night" if y[100:380, 100:420].mean() < 90 else "day"
        arrow_lbl, arrow_ang = ("NONE", 0.0)
        icon_box = None
        lanes = []
        lane_box = None
        has_then = False
        then_arrow = None
        if active:
            # First locate vertical icon band inside left-only column (never hits distance/street)
            lcol = y[20:145, 462:526]
            rc = (lcol > 145).sum(axis=1)
            iruns = find_runs_1d(rc >= 3, min_len=14, max_gap=12)
            if iruns:
                # Choose run with most bright white mass
                tall_ir = [r for r in iruns if (r[1] - r[0] + 1) >= 28]
                best_ir = tall_ir[0] if tall_ir else iruns[0]
                sy0 = max(18, 20 + best_ir[0] - 4)
                sy1 = min(148, 20 + best_ir[1] + 4)
            else:
                sy0, sy1 = 22, 138
            icon_box = find_icon_box_in_band(y, 460, 560, sy0, sy1, max_icon_w=72, merge_gap=11)
            if icon_box:
                arrow_lbl, arrow_ang = classify_arrow(
                    y[icon_box[1] : icon_box[3] + 1, icon_box[0] : icon_box[2] + 1]
                )

            # Bottom slot of Dashboard widget: either lane strip OR 'потім' pill
            strip = y[172:214, 468:772]
            if (strip > max(95, int(np.median(strip) + 28))).sum() > 45:
                has_then, then_arrow = detect_then_pill(y, 458, 785, 168, 212)
                if not has_then:
                    cand = parse_lanes_strip(strip)
                    if cand:
                        lane_box = (468, 172, 772, 214)
                        lanes = cand

        return {
            "mode": "dash_route" if (active and arrow_lbl != "NONE") else "dash_idle",
            "theme": theme,
            "card_box": [x0, y0, x1, y1],
            "icon_box": list(icon_box) if icon_box else None,
            "arrow": arrow_lbl,
            "angle_deg": round(arrow_ang, 1),
            "lane_box": list(lane_box) if lane_box else None,
            "lanes": lanes,
            "has_then": has_then,
            "then_arrow": then_arrow,
        }

    return {"mode": "other"}


def main():
    png_dir = sys.argv[1] if len(sys.argv) > 1 else "/Users/vladstar/mazda/waze_caps_2026-12-25/png"
    out_dir = sys.argv[2] if len(sys.argv) > 2 else "/Users/vladstar/mazda/waze_caps_2026-12-25"
    paths = sorted(glob.glob(os.path.join(png_dir, "*.png")))

    modes = Counter()
    fs_arrows = Counter()
    dash_arrows = Counter()
    lane_counts = Counter()
    dash_lane_counts = Counter()
    y0_hist = Counter()
    fs_then = 0
    dash_then = 0
    results = {}
    samples_by_label = {}

    for p in paths:
        name = os.path.basename(p)
        rgb = np.array(Image.open(p).convert("RGB"))
        y = to_luma(rgb)
        res = analyze_frame(y)
        results[name] = res
        m = res["mode"]
        modes[m] += 1
        if m == "waze_fs":
            fs_arrows[res["arrow"]] += 1
            y0_hist[res["card_box"][1]] += 1
            if res["lanes"]:
                lane_counts[len(res["lanes"])] += 1
            if res["has_then"]:
                fs_then += 1
            key = f"fs_{res['arrow']}_{'L' if res['lanes'] else '0'}_{'T' if res['has_then'] else '0'}"
            samples_by_label.setdefault(key, name)
        elif m == "dash_route":
            dash_arrows[res["arrow"]] += 1
            if res["lanes"]:
                dash_lane_counts[len(res["lanes"])] += 1
            if res["has_then"]:
                dash_then += 1
            key = f"dash_{res['arrow']}_{'L' if res['lanes'] else '0'}_{'T' if res['has_then'] else '0'}"
            samples_by_label.setdefault(key, name)

    print(f"=== PARSED {len(paths)} FRAMES (Y-luma only, v10) ===")
    print("Modes:", dict(modes))
    print("Fullscreen y0 top values:", dict(sorted(y0_hist.items())[:12]))
    print("Fullscreen arrows:", dict(fs_arrows))
    print("Fullscreen lane-strip counts:", dict(sorted(lane_counts.items())))
    print("Fullscreen has_then frames:", fs_then)
    print("Dashboard arrows:", dict(dash_arrows))
    print("Dashboard lane-strip counts:", dict(sorted(dash_lane_counts.items())))
    print("Dashboard has_then frames:", dash_then)

    with open(os.path.join(out_dir, "parser_results_v10.json"), "w") as f:
        json.dump(results, f, indent=2, ensure_ascii=False)

    chosen = list(samples_by_label.values())[:20]
    cols = 4
    rows = max(1, (len(chosen) + cols - 1) // cols)
    cw, ch = 400, 240
    sheet = Image.new("RGB", (cw * cols, ch * rows), (20, 20, 20))
    draw_s = ImageDraw.Draw(sheet)

    for idx, name in enumerate(chosen):
        im = Image.open(os.path.join(png_dir, name)).convert("RGB")
        dr = ImageDraw.Draw(im)
        r = results[name]
        if r.get("card_box"):
            dr.rectangle(r["card_box"], outline=(0, 255, 0), width=3)
        if r.get("icon_box"):
            dr.rectangle(r["icon_box"], outline=(255, 255, 0), width=2)
        if r.get("lane_box"):
            lx0, ly0, lx1, ly1 = r["lane_box"]
            dr.rectangle([lx0, ly0, lx1, ly1], outline=(0, 200, 255), width=2)
            for ln in r.get("lanes", []):
                color = (0, 255, 120) if ln["active"] else (180, 180, 180)
                dr.rectangle([lx0 + ln["x0"], ly0, lx0 + ln["x1"], ly1], outline=color, width=2)

        tag = f"{r['mode']} | {r.get('arrow','')}"
        if r.get("lanes"):
            tag += " | lanes:" + ",".join(
                ("*" if ln["active"] else "") + ln["shape"][0] for ln in r["lanes"]
            )
        if r.get("has_then"):
            tag += f" | then:{r.get('then_arrow') or '?'}"

        tile = im.resize((cw, ch))
        tx, ty = (idx % cols) * cw, (idx // cols) * ch
        sheet.paste(tile, (tx, ty))
        draw_s.rectangle([tx, ty, tx + cw, ty + 20], fill=(0, 0, 0))
        draw_s.text((tx + 5, ty + 4), tag, fill=(255, 255, 0))

    sheet_path = os.path.join(out_dir, "annotated_samples_v10.jpg")
    sheet.save(sheet_path, quality=90)
    print(f"Saved {sheet_path} ({len(chosen)} unique prediction types)")


if __name__ == "__main__":
    main()
