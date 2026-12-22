// SPDX-License-Identifier: AGPL-3.0-or-later
//
// AltScreen / Waze HUD bridge for Mazda Connect (CMU150) — carplayd shim.
// Copyright (C) 2026 KID MIXER-MODER.
//
// Part of an AGPL-3.0 work — see NOTICE.md for full attribution.
//
// Goal 1 passive H.264 capture mode:
//   - Leaves CarPlay 100% stock (NO ScreenCreate/ScreenRegister alt screen,
//     NO displays injection, NO SessionSetup / CopyDisplaysInfo hooks).
//   - Caches the latest SPS/PPS extradata from ScreenStreamSetAVCC.
//   - When /tmp/cap_waze exists, waits for an IDR frame (NAL type 5)
//     or a fresh SetAVCC (stream restart) before writing data.
//   - Writes up to CAP_MAX_BYTES of Annex-B H.264 to /tmp/waze_dump.h264,
//     then closes the file and removes /tmp/cap_waze (one-shot trigger).
//   - When /tmp/cap_waze does not exist, checks at most once every 500 ms.
//
// Note: previous AltScreen Phase 1 draft (alt screen creation + displays
// injection) is preserved in git commit 6cd6fe0 on feature/altscreen-waze.
//
// Build (m3-toolchain via Docker, NOT zig):
//   UNIFIED=/Users/vladstar/Documents/mazda-hud-install/gh-work/mazda-hud-unified/mazda
//   (do NOT pass -fvisibility=hidden — hooks must be exported as 'T' symbols)
//
// Trigger on CMU:
//   touch /tmp/cap_waze      # starts capture (auto-stops at 3 MB)
//   rm -f /tmp/cap_waze      # optional early stop
//   # output: /tmp/waze_dump.h264, log: /tmp/carplayd_alt.log

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
#define CAP_TRIGGER_PATH  "/tmp/cap_waze"
#define CAP_OUTPUT_PATH   "/tmp/waze_dump.h264"
#define LOG_PATH          "/tmp/carplayd_alt.log"
#define CAP_MAX_BYTES     (3U * 1024U * 1024U)
#define CAP_POLL_MS       500ULL
#define AVCC_MAX_BYTES    4096U

// ---------------------------------------------------------------------------
// Function signatures (verified from disassembly of libAirPlaySupport.so)
// ---------------------------------------------------------------------------
typedef int32_t OSStatus;

// ScreenStreamSetAVCC — delivers SPS/PPS extradata (AVCDecoderConfigurationRecord)
typedef OSStatus (*fn_ScreenStreamSetAVCC)(void* stream, const uint8_t* data, size_t size);

// ScreenStreamProcessData — libAirPlaySupport.so:0x3ab8
// ARM EABI: r0=stream, r1=data, r2=size, (r3 pad), [sp]=uint64_t displayTime, options, completion
typedef OSStatus (*fn_ScreenStreamProcessData)(
    void* stream, const uint8_t* data, size_t size,
    uint64_t displayTime, void* options, void* completion);

// ---------------------------------------------------------------------------
// Original function pointers
// ---------------------------------------------------------------------------
static fn_ScreenStreamSetAVCC    orig_ScreenStreamSetAVCC    = NULL;
static fn_ScreenStreamProcessData orig_ScreenStreamProcessData = NULL;

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_cap_mutex = PTHREAD_MUTEX_INITIALIZER;

static uint8_t  g_avcc_buf[AVCC_MAX_BYTES];
static size_t   g_avcc_len      = 0;
static uint32_t g_nal_len_size  = 4;
static void*    g_avcc_stream   = NULL;

static FILE*    g_cap_file       = NULL;
static size_t   g_cap_bytes      = 0;
static uint32_t g_cap_pkts       = 0;
static uint64_t g_last_poll_ms   = 0;
static bool     g_raw_warned     = false;
static bool     g_cap_armed      = false;   // trigger seen, waiting for IDR/SetAVCC
static bool     g_start_next_pkt = false;   // SetAVCC arrived while armed → start on next ProcessData

static const uint8_t kAnnexBStart[4] = { 0x00, 0x00, 0x00, 0x01 };

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------
static uint64_t get_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static void log_msg(const char* fmt, ...) {
    pthread_mutex_lock(&g_log_mutex);
    FILE* f = fopen(LOG_PATH, "a");
    if (f) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        fprintf(f, "[%ld.%03ld] [carplayd-cap] ",
                ts.tv_sec, ts.tv_nsec / 1000000);
        va_list args;
        va_start(args, fmt);
        vfprintf(f, fmt, args);
        va_end(args);
        fprintf(f, "\n");
        fclose(f);
    }
    pthread_mutex_unlock(&g_log_mutex);
}

static void log_hex(const char* prefix, const uint8_t* data, size_t len) {
    if (!data || len == 0) {
        log_msg("%s: <empty>", prefix);
        return;
    }
    size_t dump_len = len > 48 ? 48 : len;
    char hex_buf[48 * 3 + 1];
    for (size_t i = 0; i < dump_len; i++)
        sprintf(hex_buf + i * 3, "%02X ", data[i]);
    hex_buf[dump_len * 3] = '\0';
    log_msg("%s (total=%zu): %s", prefix, len, hex_buf);
}

// ---------------------------------------------------------------------------
// Symbol resolution
// ---------------------------------------------------------------------------
__attribute__((constructor))
static void resolve_symbols(void) {
    if (orig_ScreenStreamSetAVCC && orig_ScreenStreamProcessData)
        return;

    orig_ScreenStreamSetAVCC =
        (fn_ScreenStreamSetAVCC)dlsym(RTLD_NEXT, "ScreenStreamSetAVCC");
    orig_ScreenStreamProcessData =
        (fn_ScreenStreamProcessData)dlsym(RTLD_NEXT, "ScreenStreamProcessData");

    static bool ctor_logged = false;
    if (!ctor_logged) {
        ctor_logged = true;
        char cmdline[128] = {0};
        int cfd = open("/proc/self/cmdline", O_RDONLY);
        if (cfd >= 0) {
            ssize_t n = read(cfd, cmdline, sizeof(cmdline) - 1);
            (void)n;
            close(cfd);
        }
        for (int i = 0; i < (int)sizeof(cmdline) - 1; ++i)
            if (cmdline[i] == '\0' && cmdline[i + 1] != '\0')
                cmdline[i] = ' ';

        log_msg("constructor (passive capture) pid=%d cmd=[%s] "
                "SetAVCC=%p ProcessData=%p max_bytes=%u",
                (int)getpid(), cmdline,
                orig_ScreenStreamSetAVCC, orig_ScreenStreamProcessData,
                (unsigned)CAP_MAX_BYTES);
    }
}

// ---------------------------------------------------------------------------
// AVCC -> Annex-B helpers
// ---------------------------------------------------------------------------
static bool is_annex_b(const uint8_t* data, size_t size) {
    if (size >= 4 && data[0] == 0 && data[1] == 0 &&
        data[2] == 0 && data[3] == 1)
        return true;
    if (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1)
        return true;
    return false;
}

static size_t read_be(const uint8_t* p, uint32_t nbytes) {
    size_t v = 0;
    for (uint32_t i = 0; i < nbytes; i++)
        v = (v << 8) | p[i];
    return v;
}

static bool write_bytes_checked(FILE* f, const uint8_t* buf, size_t len) {
    if (!len) return true;
    if (fwrite(buf, 1, len, f) != len)
        return false;
    g_cap_bytes += len;
    return true;
}

// Parse AVCDecoderConfigurationRecord and emit Annex-B SPS/PPS.
static bool write_avcc_extradata(FILE* f, const uint8_t* avcc, size_t len) {
    if (!avcc || len == 0)
        return true;

    if (is_annex_b(avcc, len)) {
        return write_bytes_checked(f, avcc, len);
    }

    if (len < 7 || avcc[0] != 1) {
        uint8_t ntype = avcc[0] & 0x1F;
        if (ntype == 7 || ntype == 8) {
            if (!write_bytes_checked(f, kAnnexBStart, 4)) return false;
            return write_bytes_checked(f, avcc, len);
        }
        log_msg("WARN: AVCC version=%u len=%zu unexpected, writing raw",
                len ? avcc[0] : 0, len);
        return write_bytes_checked(f, avcc, len);
    }

    size_t off = 5;
    uint8_t num_sps = avcc[off++] & 0x1F;
    for (uint8_t i = 0; i < num_sps; i++) {
        if (off + 2 > len) return false;
        size_t sps_len = read_be(avcc + off, 2);
        off += 2;
        if (off + sps_len > len) return false;
        if (!write_bytes_checked(f, kAnnexBStart, 4)) return false;
        if (!write_bytes_checked(f, avcc + off, sps_len)) return false;
        off += sps_len;
    }

    if (off >= len) return true;
    uint8_t num_pps = avcc[off++];
    for (uint8_t i = 0; i < num_pps; i++) {
        if (off + 2 > len) return false;
        size_t pps_len = read_be(avcc + off, 2);
        off += 2;
        if (off + pps_len > len) return false;
        if (!write_bytes_checked(f, kAnnexBStart, 4)) return false;
        if (!write_bytes_checked(f, avcc + off, pps_len)) return false;
        off += pps_len;
    }

    return true;
}

static bool validate_avcc_framing(const uint8_t* data, size_t size,
                                  uint32_t nal_len_size) {
    if (nal_len_size == 0 || nal_len_size > 4 || size <= nal_len_size)
        return false;
    size_t off = 0;
    while (off < size) {
        if (off + nal_len_size > size)
            return false;
        size_t nlen = read_be(data + off, nal_len_size);
        off += nal_len_size;
        if (nlen == 0 || off + nlen > size)
            return false;
        off += nlen;
    }
    return off == size;
}

static bool write_video_packet(FILE* f, const uint8_t* data, size_t size,
                               uint32_t nal_len_size) {
    if (!data || size == 0)
        return true;

    if (is_annex_b(data, size)) {
        return write_bytes_checked(f, data, size);
    }

    if (validate_avcc_framing(data, size, nal_len_size)) {
        size_t off = 0;
        while (off < size) {
            size_t nlen = read_be(data + off, nal_len_size);
            off += nal_len_size;
            if (!write_bytes_checked(f, kAnnexBStart, 4)) return false;
            if (!write_bytes_checked(f, data + off, nlen)) return false;
            off += nlen;
        }
        return true;
    }

    if (!g_raw_warned) {
        g_raw_warned = true;
        log_hex("WARN: non-AnnexB/non-AVCC packet, writing raw", data, size);
    }
    return write_bytes_checked(f, data, size);
}

static bool packet_has_idr(const uint8_t* data, size_t size,
                           uint32_t nal_len_size) {
    if (is_annex_b(data, size)) {
        for (size_t i = 0; i + 4 < size; ) {
            if (data[i] == 0 && data[i+1] == 0 && data[i+2] == 0 && data[i+3] == 1) {
                if ((data[i+4] & 0x1f) == 5) return true;
                i += 4;
            } else if (data[i] == 0 && data[i+1] == 0 && data[i+2] == 1) {
                if ((data[i+3] & 0x1f) == 5) return true;
                i += 3;
            } else {
                i++;
            }
        }
    } else if (validate_avcc_framing(data, size, nal_len_size)) {
        size_t off = 0;
        while (off + nal_len_size < size) {
            size_t nlen = read_be(data + off, nal_len_size);
            off += nal_len_size;
            if (nlen > 0 && off < size && (data[off] & 0x1f) == 5)
                return true;
            off += nlen;
        }
    }
    return false;
}

static bool open_capture_locked(void* stream) {
    g_cap_file = fopen(CAP_OUTPUT_PATH, "wb");
    g_cap_bytes = 0;
    g_cap_pkts = 0;
    g_raw_warned = false;
    g_cap_armed = false;
    g_start_next_pkt = false;
    if (!g_cap_file) {
        log_msg("ERROR: cannot open %s for writing", CAP_OUTPUT_PATH);
        return false;
    }
    log_msg("capture started: stream=%p avcc_len=%zu nal_len_size=%u output=%s",
            stream, g_avcc_len, g_nal_len_size, CAP_OUTPUT_PATH);
    if (g_avcc_len > 0)
        write_avcc_extradata(g_cap_file, g_avcc_buf, g_avcc_len);
    else
        log_msg("WARN: no cached AVCC yet (stream=%p)", stream);
    return true;
}

static void close_capture_locked(const char* reason, bool remove_trigger) {
    if (g_cap_file) {
        fflush(g_cap_file);
        fclose(g_cap_file);
        g_cap_file = NULL;
    }
    log_msg("capture stopped (%s): bytes=%zu packets=%u file=%s",
            reason, g_cap_bytes, g_cap_pkts, CAP_OUTPUT_PATH);
    if (remove_trigger)
        unlink(CAP_TRIGGER_PATH);
}

// ---------------------------------------------------------------------------
// Exported hooks
// ---------------------------------------------------------------------------
extern "C"
OSStatus ScreenStreamSetAVCC(void* stream, const uint8_t* data, size_t size) {
    resolve_symbols();

    if (data && size > 0) {
        pthread_mutex_lock(&g_cap_mutex);
        size_t copy_len = size <= AVCC_MAX_BYTES ? size : AVCC_MAX_BYTES;
        memcpy(g_avcc_buf, data, copy_len);
        g_avcc_len = copy_len;
        g_avcc_stream = stream;
        if (copy_len >= 5 && data[0] == 1)
            g_nal_len_size = (data[4] & 0x03U) + 1U;
        else
            g_nal_len_size = 4;

        if (g_cap_armed) {
            g_start_next_pkt = true;
            log_msg("SetAVCC while armed → will start capture on next ProcessData");
        } else if (g_cap_file && g_cap_bytes + copy_len + 16 <= CAP_MAX_BYTES) {
            write_avcc_extradata(g_cap_file, g_avcc_buf, g_avcc_len);
        }
        pthread_mutex_unlock(&g_cap_mutex);

        log_hex("SetAVCC cached", data, size);
    }

    return orig_ScreenStreamSetAVCC
        ? orig_ScreenStreamSetAVCC(stream, data, size) : -1;
}

extern "C"
OSStatus ScreenStreamProcessData(void* stream, const uint8_t* data,
                                 size_t size, uint64_t displayTime,
                                 void* options, void* completion) {
    resolve_symbols();

    uint64_t now_ms = get_monotonic_ms();

    pthread_mutex_lock(&g_cap_mutex);

    // State machine: idle → armed (trigger seen) → capturing
    if (!g_cap_file && !g_cap_armed) {
        if (now_ms - g_last_poll_ms >= CAP_POLL_MS) {
            g_last_poll_ms = now_ms;
            if (access(CAP_TRIGGER_PATH, F_OK) == 0) {
                g_cap_armed = true;
                g_start_next_pkt = false;
                log_msg("armed: waiting for IDR or fresh SetAVCC before capture");
            }
        }
    }

    if (g_cap_armed && !g_cap_file && data && size > 0) {
        bool should_start = g_start_next_pkt ||
                            packet_has_idr(data, size, g_nal_len_size);
        if (should_start) {
            log_msg("capture trigger: %s",
                    g_start_next_pkt ? "SetAVCC refresh" : "IDR frame detected");
            open_capture_locked(stream);
        }
    }

    if (g_cap_file) {
        if (now_ms - g_last_poll_ms >= CAP_POLL_MS) {
            g_last_poll_ms = now_ms;
            if (access(CAP_TRIGGER_PATH, F_OK) != 0) {
                close_capture_locked("trigger removed", false);
            }
        }
    }

    if (g_cap_file && data && size > 0) {
        if (g_cap_bytes + size + 32 > CAP_MAX_BYTES) {
            close_capture_locked("size cap reached", true);
        } else {
            if (!write_video_packet(g_cap_file, data, size, g_nal_len_size)) {
                close_capture_locked("write error", true);
            } else {
                g_cap_pkts++;
            }
        }
    }
    pthread_mutex_unlock(&g_cap_mutex);

    return orig_ScreenStreamProcessData
        ? orig_ScreenStreamProcessData(stream, data, size,
                                       displayTime, options, completion)
        : -1;
}
