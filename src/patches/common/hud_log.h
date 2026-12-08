// Per-process HUD activity logger — gated by hud_log=true in libpatch.conf.
//
// Each shim process gets its own log file (hud_shim_<tag>.log) so there is no
// cross-process file contention between jciCARPLAY and jciAAPA.
// Rotates at ~5 MB (rename to .old).  Thread-safe (pthread mutex).
//
// Usage:
//   hud_log_init("cp");                      // once, at shim startup
//   HUD_LOG("CP", "icon=%u dist=%u ...", icon, dist, ...);

#ifndef LIBPATCH_COMMON_HUD_LOG_H
#define LIBPATCH_COMMON_HUD_LOG_H

#include <cstdio>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hud_log_detail {

static const char *const kConfPath   = "/data_persist/oem-aa-mod/libpatch.conf";
static const long        kMaxBytes   = 5L * 1024 * 1024;   // 5 MB
static const int         kCheckEvery = 64;                  // check size every N writes

struct State {
    std::FILE        *fp;
    pthread_mutex_t   mtx;
    int               write_count;
    bool              inited;
    char              log_path[64];
    char              log_path_old[72];
    char              last_msg[256];
    std::time_t       last_time;
};

inline State &state() {
    static State s = { nullptr, PTHREAD_MUTEX_INITIALIZER, 0, false, {}, {}, {}, 0 };
    return s;
}

inline volatile bool &enabled_flag() {
    static volatile bool e = false;
    return e;
}

inline void ensure_dir() {
    struct stat st;
    if (stat("/data_persist/log", &st) != 0) {
        mkdir("/data_persist/log", 0755);
    }
}

inline bool read_hud_log_flag() {
    std::FILE *f = std::fopen(kConfPath, "r");
    if (!f) return false;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\0' || *p == '\n') continue;
        if (strncasecmp(p, "hud_log", 7) != 0) continue;
        p += 7;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '=') continue;
        ++p;
        while (*p == ' ' || *p == '\t') ++p;
        std::fclose(f);
        return (strncasecmp(p, "true", 4) == 0 ||
                strncasecmp(p, "yes", 3)  == 0 ||
                strncasecmp(p, "on", 2)   == 0 ||
                *p == '1');
    }
    std::fclose(f);
    return false;
}

inline void rotate_if_needed(State &s) {
    if (++s.write_count < kCheckEvery) return;
    s.write_count = 0;
    if (!s.fp) return;
    long pos = std::ftell(s.fp);
    if (pos < kMaxBytes) return;
    std::fclose(s.fp);
    rename(s.log_path, s.log_path_old);
    s.fp = std::fopen(s.log_path, "a");
}

} // namespace hud_log_detail

// tag: short process id ("cp" or "aa") — determines log filename.
inline void hud_log_init(const char *tag) {
    hud_log_detail::State &s = hud_log_detail::state();
    pthread_mutex_lock(&s.mtx);
    if (!s.inited) {
        s.inited = true;
        snprintf(s.log_path, sizeof(s.log_path),
                      "/data_persist/log/hud_shim_%s.log", tag);
        snprintf(s.log_path_old, sizeof(s.log_path_old),
                      "/data_persist/log/hud_shim_%s.log.old", tag);
        if (hud_log_detail::read_hud_log_flag()) {
            hud_log_detail::ensure_dir();
            s.fp = std::fopen(s.log_path, "a");
            hud_log_detail::enabled_flag() = true;
        }
    }
    pthread_mutex_unlock(&s.mtx);
}

#define HUD_LOG(src, fmt, ...)                                                 \
    do {                                                                       \
        if (!hud_log_detail::enabled_flag()) break;                            \
        hud_log_detail::State &_s = hud_log_detail::state();                   \
        pthread_mutex_lock(&_s.mtx);                                           \
        if (_s.fp) {                                                           \
            char _msg[256];                                                    \
            std::snprintf(_msg, sizeof(_msg), src " " fmt, ##__VA_ARGS__);     \
            std::time_t _now = std::time(nullptr);                             \
            if (std::strcmp(_msg, _s.last_msg) != 0 ||                         \
                (_now - _s.last_time) >= 2) {                                  \
                char _ts[20];                                                  \
                struct tm _tm;                                                 \
                localtime_r(&_now, &_tm);                                      \
                std::strftime(_ts, sizeof(_ts), "%Y-%m-%dT%H:%M:%S", &_tm);    \
                std::fprintf(_s.fp, "%s %s\n", _ts, _msg);                     \
                std::fflush(_s.fp);                                            \
                hud_log_detail::rotate_if_needed(_s);                          \
                _s.last_time = _now;                                           \
                std::snprintf(_s.last_msg, sizeof(_s.last_msg), "%s", _msg);   \
            }                                                                  \
        }                                                                      \
        pthread_mutex_unlock(&_s.mtx);                                         \
    } while (0)

#endif // LIBPATCH_COMMON_HUD_LOG_H
