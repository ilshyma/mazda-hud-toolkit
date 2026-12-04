// SPDX-License-Identifier: AGPL-3.0-or-later
//
// CMU factory settings auto-detection from blm_settings-system.xml.
//
// Reads the read-only rootfs settings XML once at shim load to determine:
//   - Destination (1..12) → left-hand vs right-hand traffic market
//   - UnitsDistance (1=KM, 2=Miles) → speed/distance display unit
//
// This replaces the need for the installer-written /data_persist/hud_config
// in most cases. hud_config is still respected as an explicit override
// when present (checked at the call sites, not here).
//
// Header-only, same convention as hud_config.h / config.h.

#ifndef LIBPATCH_COMMON_CMU_CONFIG_H
#define LIBPATCH_COMMON_CMU_CONFIG_H

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

namespace cmu_config {

constexpr const char *kSettingsXml =
    "/jci/settings/configurations/blm_settings-system.xml";

// Destination enum (factory-set, read-only rootfs):
//   1=JP, 2=NA, 3=EU, 4=UK, 5=AU, 6=RHD, 7=LHD,
//   8=ChinaTaiwan, 9=4A, 10=MX, 11=BR, 12=CA
// LHT markets: JP(1), UK(4), AU(5), RHD(6)
//
// UnitsDistance enum (user-changeable via settings UI):
//   1=KM (EU default), 2=Miles

struct CmuSettings {
    int  destination;     // 1..12, 0 = unknown/not read
    int  units_distance;  // 1=KM, 2=Miles, 0 = unknown
    bool loaded;
};

inline CmuSettings &instance()
{
    static CmuSettings s = { 0, 0, false };
    return s;
}

inline void load()
{
    CmuSettings &s = instance();
    if (s.loaded) return;
    s.loaded = true;

    FILE *f = fopen(kSettingsXml, "re");
    if (!f) return;

    // Simple line-by-line scan. The XML is factory-set and well-formed;
    // we only need two values from <Node key="..."> elements under
    // SystemSettings. The _MIN_/_MAX_ child nodes have different keys
    // so they won't false-match.
    char line[512];
    bool in_sys = false;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "key=\"SystemSettings\""))
            in_sys = true;
        else if (in_sys && strstr(line, "</Group>"))
            in_sys = false;
        if (!in_sys) continue;

        if (strstr(line, "key=\"Destination\"") &&
            strstr(line, "data=\"S16\"")) {
            const char *v = strstr(line, "value=\"");
            if (v) s.destination = atoi(v + 7);
        }
        if (strstr(line, "key=\"UnitsDistance\"") &&
            strstr(line, "data=\"S16\"")) {
            const char *v = strstr(line, "value=\"");
            if (v) s.units_distance = atoi(v + 7);
        }

        if (s.destination > 0 && s.units_distance > 0)
            break;
    }
    fclose(f);
}

inline bool is_lht()
{
    int d = instance().destination;
    return d == 1 || d == 4 || d == 5 || d == 6;
}

inline bool is_mph()
{
    return instance().units_distance == 2;
}

} // namespace cmu_config

#endif // LIBPATCH_COMMON_CMU_CONFIG_H
