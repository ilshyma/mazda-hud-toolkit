# Waze CarPlay Arrow & Lane Parsing Logic (420-Frame Lviv Dataset, 2026-12-25)

## Dataset Summary (`waze_caps_2026-12-25/png/`, 420 × `800×480` UYVY422→PNG)
- **Waze Fullscreen (day & night):** 226 frames
  - Toolbar hidden (`y0 ≈ 8..10`): simple (`~137–150 px`), with lanes (`~178–200 px`), with `"потім"` / lanes+`"потім"` (`~225–235 px`), arrival without distance (`~87 px`, frame `fb1_up651s_00002_p0.png`).
  - Toolbar visible (`Стоп` / search): shifted down by **`+80 px`** (`y0 ≈ 88..98`).
  - **2-line street names** expand the card vertically (`вул. Богдана / Хмельницького`, `вул. Володимира / Великого`).
- **CarPlay Dashboard (split-screen):** 58 frames (`38` day + `20` night) — nav card is on the **right** (`x ≈ 460..788`).
- **Negative / other:** 4 Mazda boot logos + 140 other frames (no-route / overlays / dark screens).
- **24 unique Fullscreen maneuver icons** extracted to `unique_fs_cards.jpg`.

## Exact Layout & Detection Algorithm (runs directly on UYVY422 `Y` luma channel — zero RGB conversion!)

### Step 1: Detect Screen Mode (Fullscreen vs Dashboard vs None)
1. **Fullscreen Waze Card** (search `x ∈ [91..449], y ∈ [0..270]`):
   - Pure black rounded card (`Y < 26`, row coverage `> 72%`).
   - Find the contiguous vertical span `[y0..y1]` of the card (**do NOT hardcode `y0`**, because top toolbar shifts it from `y0=8` → `y0=88..98`).
   - **Pure black card stays pure black in BOTH day and night themes**, so one detector handles both!
   - Note: `y0..y1` includes the slightly lighter `"потім"` bar (`Y < 50`) when present — detect bottom edge with `Y < 50` after finding the black core.
2. **Dashboard Split-Screen Card** (search `x ∈ [460..780], y ∈ [12..225]`):
   - Triggered only when no Fullscreen card is present.
   - Left map `x ∈ [91..438]`, dark gap around `x ∈ [440..455]`, dark slate top-right widget (`Y < 100`).
   - Active route check: count bright pixels (`Y > 180`) in the arrow+distance zone (`> 600` px) to separate active navigation from idle `"Пошук"`.

### Step 2: Segment Inside the Card (Relative to `[x0, y0, y1]`)
Never rely on fixed heights from the bottom — **segment horizontally by bright-pixel row projections (`Y > 180`)**:
1. **Top Row (Icon + Distance):** first bright band inside `[y0+8 .. y0+78]` (`h ≈ 44–68 px`):
   - **Icon box:** left ~`75 px` (`x0+14 .. x0+92`) — always cleanly separated from digits.
   - **Distance box:** right of icon box (`x0+95 .. x0+330`) — digits + unit (`m` / `km`).
   - Edge case: if there is only text and no distance (e.g. `Дім` arrival card `h≈87 px`), report `ARRIVAL` or ignore.
2. **Street Name Row (optional):** 1 or 2 bright bands between `y0+80` and the lane strip (height `~22–24 px` per line; absent in frame `fb1_up1534s_00122_p1.png`).
3. **Lane Guidance Strip (optional):** detected by BOTH:
   - Total card height `h >= 165 px`, AND
   - A row band of **small arrows (`h ≈ 24–32 px`)** separated by thin **vertical lane divider ticks (`|`)** inside the lower portion of the card (above `"потім"` if present).
4. **`"потім"` Chained Next-Turn Strip (optional):**
   - Look for the small pill at the bottom (`y1-42 .. y1`) containing text `"потім"` on the left (`x0+12..x0+75`) and a **tiny mini-arrow (`~20×20 px`) on the far right** (`x1-36..x1-10`).

### Step 3: Arrow Classification (Geometry / Angle + Special Templates)
All Waze arrows are crisp monochrome white glyphs on pure black:
1. **Arrival checkered flag** (`50 m / The Wall`, `110 m / Дім`): high internal checkerboard edge density (`4+` alternating bright/dark transitions across both X and Y inside icon box).
2. **Roundabout with exit number `(2)`** (`550 m / вул. Володимира Великого`): circular ring contour (closed loop or broken arc around a centered digit); read inner digit (`1..6`) with the same digit template matcher used for distance.
3. **Directional arrows (angle-based, no ML):**
   - Extract connected white foreground component in icon box.
   - Find vertical stem base (bottom centroid) vs arrowhead tip (furthest/topmost high-density endpoint) and compute deflection angle `θ` from straight up (`0°`):
     - `|θ| < 20°` → **STRAIGHT (`↑`)**
     - `20° ≤ |θ| < 65°` → **SLIGHT / FORK** (`↗` / `↖`)
     - `65° ≤ |θ| < 165°` → **TURN** (`↱` / `↰`)
     - U-turn test: **two parallel vertical legs** (two distinct x-peaks at bottom half) joined by a top arc (`∩`) → **U-TURN** (`fb1_up1975s_00164_p2.png`).
   - Sign of horizontal offset (`tip_x - stem_x`) gives LEFT vs RIGHT.

### Step 4: Lane Strip Classification (Brightness Threshold = Active vs Inactive!)
In Waze CarPlay, **recommended lanes are bright white (`Y > 190`)**, non-recommended lanes are **dim gray (`Y ≈ 80..150`)** — super clean separation in `Y` channel!
1. Split lane strip horizontally by vertical connected components (filtering out thin `1–3 px` vertical divider ticks `|` that sit between lanes).
2. For each lane icon `[lx0..lx1]`:
   - `active = (max_Y > 190 and count(Y > 180) > 25% of bright+dim pixels)` — distinguishes **active** (`bright`) from **inactive** (`dim`) with near-100% margin!
   - Classify each lane arrow shape into bitmask: `STRAIGHT` (`↑`), `LEFT` (`↰`), `RIGHT` (`↱`), `SLIGHT_LEFT`/`SLIGHT_RIGHT`, `FORK` (`↑↱` / `↑↰` — check for 2 upper branches above a single stem!).
3. Output compact array: `lanes = [(mask, active), ...]` (works for 2, 3, 4+ lanes automatically!).

### Step 5: Anti-Noise Gating (Production Safety)
- **2 consecutive matching reads** before changing HUD state (prevents transient animations / popup glitches like `fb1_up506s_00034_p0.png`).
- **3 s hold/clear timeout** when card disappears.
- **Native iAP2 priority:** only push parsed Waze data when native iAP2 navigation is silent `> 3 s`.
