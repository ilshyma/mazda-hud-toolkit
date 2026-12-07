// Persistent HUD activity logger — always active, independent of LOG_LEVEL.
//
// Writes every HUD D-Bus send to /data_persist/log/hud_shim.log so we can
// diagnose "HUD not showing" issues from USB-collected logs.  Rotates at
// ~5 MB (rename to .old).  Thread-safe (pthread mutex).
//
// Usage:
//   hud_log_init();                      // once, at shim startup
//   HUD_LOG("CP", "icon=%u dist=%u unit=%u street=\"%s\" lht=%d",
//           icon, dist, unit, street, lht);

#ifndef LIBPATCH_COMMON_HUD_LOG_H
#define LIBPATCH_COMMON_HUD_LOG_H

#include <cstdio>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

namespace hud_log_detail {

static const char *const kLogPath    = "/data_persist/log/hud_shim.log";
static const char *const kLogPathOld = "/data_persist/log/hud_shim.log.old";
static const long        kMaxBytes   = 5L * 1024 * 1024;   // 5 MB
static const int         kCheckEvery = 64;                  // check size every N writes

struct State {
    std::FILE        *fp;
    pthread_mutex_t   mtx;
    int               write_count;
    bool              inited;
};

inline State &state() {
    static State s = { nullptr, PTHREAD_MUTEX_INITIALIZER, 0, false };
    return s;
}

inline void ensure_dir() {
    struct stat st;
    if (stat("/data_persist/log", &st) != 0) {
        mkdir("/data_persist/log", 0755);
    }
}

inline void rotate_if_needed(State &s) {
    if (++s.write_count < kCheckEvery) return;
    s.write_count = 0;
    if (!s.fp) return;
    long pos = std::ftell(s.fp);
    if (pos < kMaxBytes) return;
    std::fclose(s.fp);
    rename(kLogPath, kLogPathOld);
    s.fp = std::fopen(kLogPath, "a");
}

} // namespace hud_log_detail

inline void hud_log_init() {
    hud_log_detail::State &s = hud_log_detail::state();
    pthread_mutex_lock(&s.mtx);
    if (!s.inited) {
        hud_log_detail::ensure_dir();
        s.fp = std::fopen(hud_log_detail::kLogPath, "a");
        s.inited = true;
    }
    pthread_mutex_unlock(&s.mtx);
}

#define HUD_LOG(src, fmt, ...)                                                 \
    do {                                                                       \
        hud_log_detail::State &_s = hud_log_detail::state();                   \
        pthread_mutex_lock(&_s.mtx);                                           \
        if (_s.fp) {                                                           \
            char _ts[20];                                                      \
            time_t _now = time(nullptr);                                       \
            struct tm _tm;                                                     \
            localtime_r(&_now, &_tm);                                          \
            strftime(_ts, sizeof(_ts), "%Y-%m-%dT%H:%M:%S", &_tm);            \
            std::fprintf(_s.fp, "%s " src " " fmt "\n", _ts, ##__VA_ARGS__);   \
            std::fflush(_s.fp);                                                \
            hud_log_detail::rotate_if_needed(_s);                              \
        }                                                                      \
        pthread_mutex_unlock(&_s.mtx);                                         \
    } while (0)

#endif // LIBPATCH_COMMON_HUD_LOG_H
