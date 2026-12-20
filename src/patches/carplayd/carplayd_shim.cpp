// SPDX-License-Identifier: AGPL-3.0-or-later
//
// AltScreen / Waze HUD bridge for Mazda Connect (CMU150) — carplayd shim.
// Copyright (C) 2026 KID MIXER-MODER.
//
// Part of an AGPL-3.0 work — see NOTICE.md for full attribution.
//
// Phase 1 logging-only shim: LD_PRELOAD into carplayd to register a second
// (cluster) display via ScreenCreate+ScreenRegister and log whether iOS
// opens a stream type=111 for it.  No AVCC conversion, no IPC — just logging.
//
// Build (m3-toolchain via Docker, NOT zig):
//   see reference-hud-build-method.md
//
// Deploy:
//   scp -P 36000 -i ~/.ssh/id_rsa_cmu libpatch-carplayd.so \
//     cmu@192.168.53.1:/data_persist/cp-hud-mod/
//   ssh: mount -o rw,remount /
//        cp /jci/sm/sm.conf /data_persist/cp-hud-mod/sm.conf.bak
//        # In sm.conf for name="carplayd": set reset_board="no", add:
//        # <environ_var env_name="LD_PRELOAD"
//        #   env_value="/data_persist/cp-hud-mod/libpatch-carplayd.so"/>
//        sync && mount -o ro,remount / && reboot

#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ---------------------------------------------------------------------------
// Minimal CoreFoundation types — no Apple SDK needed for zig cross-compile
// ---------------------------------------------------------------------------
typedef const void* CFTypeRef;
typedef const void* CFAllocatorRef;
typedef const void* CFStringRef;
typedef const void* CFNumberRef;
typedef const void* CFDictionaryRef;
typedef void* CFMutableDictionaryRef;
typedef void* CFMutableArrayRef;
typedef int32_t OSStatus;
typedef long CFIndex;
typedef uint32_t CFStringEncoding;
typedef int CFNumberType;

#define kCFStringEncodingUTF8 0x08000100
#define kCFNumberSInt32Type   3
#define kCFNumberSInt64Type   4

// ---------------------------------------------------------------------------
// Function signatures (verified from disassembly of libAirPlaySupport.so)
// ---------------------------------------------------------------------------

// ScreenCreate — libAirPlaySupport.so:0x2b38
// outScreen receives the new ScreenRef; returns OSStatus (0 = kNoErr).
typedef OSStatus (*fn_ScreenCreate)(void** outScreen, CFDictionaryRef inParams);

// ScreenRegister — libAirPlaySupport.so:0x306c
typedef OSStatus (*fn_ScreenRegister)(void* screen);

// ScreenStreamCreate — libAirPlaySupport.so:0x3574
typedef OSStatus (*fn_ScreenStreamCreate)(CFDictionaryRef inOptions, void** outStream);

// ScreenStreamSetAVCC — delivers SPS/PPS extradata
typedef OSStatus (*fn_ScreenStreamSetAVCC)(void* stream, const uint8_t* data, size_t size);

// ScreenStreamProcessData — libAirPlaySupport.so:0x3ab8
// ARM EABI: r0=stream, r1=data, r2=size, (r3 pad), [sp]=uint64_t displayTime, options, completion
typedef OSStatus (*fn_ScreenStreamProcessData)(
    void* stream, const uint8_t* data, size_t size,
    uint64_t displayTime, void* options, void* completion);

// ---------------------------------------------------------------------------
// CoreFoundation function signatures (resolved at runtime via dlsym)
// ---------------------------------------------------------------------------
typedef CFMutableDictionaryRef (*fn_CFDictionaryCreateMutable)(
    CFAllocatorRef allocator, CFIndex capacity,
    const void* keyCallBacks, const void* valueCallBacks);
typedef void (*fn_CFDictionarySetValue)(
    CFMutableDictionaryRef dict, const void* key, const void* value);
typedef CFIndex (*fn_CFDictionaryGetCount)(CFDictionaryRef dict);
typedef void (*fn_CFDictionaryGetKeysAndValues)(
    CFDictionaryRef dict, const void** keys, const void** values);
typedef CFStringRef (*fn_CFStringCreateWithCString)(
    CFAllocatorRef alloc, const char* cStr, CFStringEncoding encoding);
typedef bool (*fn_CFStringGetCString)(
    CFStringRef str, char* buffer, CFIndex bufferSize, CFStringEncoding encoding);
typedef CFNumberRef (*fn_CFNumberCreate)(
    CFAllocatorRef allocator, CFNumberType theType, const void* valuePtr);
typedef bool (*fn_CFNumberGetValue)(
    CFNumberRef number, CFNumberType theType, void* valuePtr);
typedef unsigned long (*fn_CFGetTypeID)(CFTypeRef cf);
typedef unsigned long (*fn_CFStringGetTypeID)(void);
typedef unsigned long (*fn_CFNumberGetTypeID)(void);
typedef void (*fn_CFRelease)(CFTypeRef cf);
typedef unsigned long (*fn_CFArrayGetTypeID)(void);
typedef CFIndex (*fn_CFArrayGetCount)(CFTypeRef theArray);
typedef const void* (*fn_CFArrayGetValueAtIndex)(CFTypeRef theArray, CFIndex idx);
typedef unsigned long (*fn_CFDictionaryGetTypeID)(void);
typedef void (*fn_CFArrayAppendValue)(CFMutableArrayRef theArray,
                                      const void* value);

// ---------------------------------------------------------------------------
// AirPlay display info (libAirPlay.so) — needed to announce alt screen to iOS
// ---------------------------------------------------------------------------
typedef CFDictionaryRef (*fn_CopyDisplaysInfo)(void* session, OSStatus* outErr);
typedef OSStatus (*fn_InfoArrayAddScreenDisplay)(
    CFMutableDictionaryRef info, void* screen, CFDictionaryRef params,
    int nightMode);
typedef OSStatus (*fn_SessionSetup)(
    void* session, CFDictionaryRef inRequest, CFDictionaryRef* outResponse);
typedef void* (*fn_ScreenCopyMain)(void);

// ---------------------------------------------------------------------------
// Original function pointers (resolved via dlsym(RTLD_NEXT, ...))
// ---------------------------------------------------------------------------
static fn_ScreenCreate          orig_ScreenCreate          = NULL;
static fn_ScreenRegister        orig_ScreenRegister        = NULL;
static fn_ScreenStreamCreate    orig_ScreenStreamCreate    = NULL;
static fn_ScreenStreamSetAVCC   orig_ScreenStreamSetAVCC   = NULL;
static fn_ScreenStreamProcessData orig_ScreenStreamProcessData = NULL;

// AirPlay display info
static fn_CopyDisplaysInfo      orig_CopyDisplaysInfo      = NULL;
static fn_SessionSetup          orig_SessionSetup          = NULL;
static fn_InfoArrayAddScreenDisplay pInfoArrayAddScreenDisplay = NULL;
static fn_ScreenCopyMain         pScreenCopyMain             = NULL;

// CoreFoundation (resolved via dlsym(RTLD_DEFAULT, ...))
static fn_CFDictionaryCreateMutable   pCFDictionaryCreateMutable   = NULL;
static fn_CFDictionarySetValue        pCFDictionarySetValue        = NULL;
static fn_CFDictionaryGetCount        pCFDictionaryGetCount        = NULL;
static fn_CFDictionaryGetKeysAndValues pCFDictionaryGetKeysAndValues = NULL;
static fn_CFStringCreateWithCString   pCFStringCreateWithCString   = NULL;
static fn_CFStringGetCString          pCFStringGetCString          = NULL;
static fn_CFNumberCreate              pCFNumberCreate              = NULL;
static fn_CFNumberGetValue            pCFNumberGetValue            = NULL;
static fn_CFGetTypeID                 pCFGetTypeID                 = NULL;
static fn_CFStringGetTypeID           pCFStringGetTypeID           = NULL;
static fn_CFNumberGetTypeID           pCFNumberGetTypeID           = NULL;
static fn_CFArrayGetTypeID            pCFArrayGetTypeID            = NULL;
static fn_CFArrayGetCount             pCFArrayGetCount             = NULL;
static fn_CFArrayGetValueAtIndex      pCFArrayGetValueAtIndex      = NULL;
static fn_CFDictionaryGetTypeID       pCFDictionaryGetTypeID       = NULL;
static fn_CFRelease                   pCFRelease                   = NULL;
static fn_CFArrayAppendValue          orig_CFArrayAppendValue      = NULL;
static const void* pKeyCallBacks   = NULL;
static const void* pValueCallBacks = NULL;

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool  g_alt_registered = false;
static void* g_main_screen    = NULL;
static void* g_alt_screen     = NULL;
static const void* g_last_main_display = NULL;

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
    FILE* f = fopen("/tmp/carplayd_alt.log", "a");
    if (f) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        fprintf(f, "[%ld.%03ld] [carplayd-shim] ",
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
    size_t dump_len = len > 64 ? 64 : len;
    char hex_buf[64 * 3 + 1];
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
    if (orig_ScreenCreate && orig_ScreenRegister && pCFDictionaryCreateMutable)
        return;

    // AirPlaySupport / CarPlay hooks
    orig_ScreenCreate       = (fn_ScreenCreate)dlsym(RTLD_NEXT, "ScreenCreate");
    orig_ScreenRegister     = (fn_ScreenRegister)dlsym(RTLD_NEXT, "ScreenRegister");
    orig_ScreenStreamCreate = (fn_ScreenStreamCreate)dlsym(RTLD_NEXT, "ScreenStreamCreate");
    orig_ScreenStreamSetAVCC = (fn_ScreenStreamSetAVCC)dlsym(RTLD_NEXT, "ScreenStreamSetAVCC");
    orig_ScreenStreamProcessData = (fn_ScreenStreamProcessData)dlsym(RTLD_NEXT, "ScreenStreamProcessData");

    // CoreFoundation
    pCFDictionaryCreateMutable = (fn_CFDictionaryCreateMutable)dlsym(RTLD_DEFAULT, "CFDictionaryCreateMutable");
    pCFDictionarySetValue = (fn_CFDictionarySetValue)dlsym(RTLD_DEFAULT, "CFDictionarySetValue");
    pCFDictionaryGetCount = (fn_CFDictionaryGetCount)dlsym(RTLD_DEFAULT, "CFDictionaryGetCount");
    pCFDictionaryGetKeysAndValues = (fn_CFDictionaryGetKeysAndValues)dlsym(RTLD_DEFAULT, "CFDictionaryGetKeysAndValues");
    pCFStringCreateWithCString = (fn_CFStringCreateWithCString)dlsym(RTLD_DEFAULT, "CFStringCreateWithCString");
    pCFStringGetCString = (fn_CFStringGetCString)dlsym(RTLD_DEFAULT, "CFStringGetCString");
    pCFNumberCreate = (fn_CFNumberCreate)dlsym(RTLD_DEFAULT, "CFNumberCreate");
    pCFNumberGetValue = (fn_CFNumberGetValue)dlsym(RTLD_DEFAULT, "CFNumberGetValue");
    pCFGetTypeID = (fn_CFGetTypeID)dlsym(RTLD_DEFAULT, "CFGetTypeID");
    pCFStringGetTypeID = (fn_CFStringGetTypeID)dlsym(RTLD_DEFAULT, "CFStringGetTypeID");
    pCFNumberGetTypeID = (fn_CFNumberGetTypeID)dlsym(RTLD_DEFAULT, "CFNumberGetTypeID");
    pCFArrayGetTypeID = (fn_CFArrayGetTypeID)dlsym(RTLD_DEFAULT, "CFArrayGetTypeID");
    pCFArrayGetCount = (fn_CFArrayGetCount)dlsym(RTLD_DEFAULT, "CFArrayGetCount");
    pCFArrayGetValueAtIndex = (fn_CFArrayGetValueAtIndex)dlsym(RTLD_DEFAULT, "CFArrayGetValueAtIndex");
    pCFDictionaryGetTypeID = (fn_CFDictionaryGetTypeID)dlsym(RTLD_DEFAULT, "CFDictionaryGetTypeID");
    pCFRelease = (fn_CFRelease)dlsym(RTLD_DEFAULT, "CFRelease");
    orig_CFArrayAppendValue = (fn_CFArrayAppendValue)dlsym(
        RTLD_NEXT, "CFArrayAppendValue");

    // AirPlay display info (libAirPlay.so)
    orig_CopyDisplaysInfo = (fn_CopyDisplaysInfo)dlsym(
        RTLD_NEXT, "AirPlayReceiverSessionScreen_CopyDisplaysInfo");
    orig_SessionSetup = (fn_SessionSetup)dlsym(
        RTLD_NEXT, "AirPlayReceiverSessionSetup");
    pInfoArrayAddScreenDisplay = (fn_InfoArrayAddScreenDisplay)dlsym(
        RTLD_DEFAULT, "AirPlayInfoArrayAddScreenDisplay");
    pScreenCopyMain = (fn_ScreenCopyMain)dlsym(
        RTLD_DEFAULT, "ScreenCopyMain");

    // Dict callback structs — try standard CF, then CFLite names
    pKeyCallBacks   = dlsym(RTLD_DEFAULT, "kCFTypeDictionaryKeyCallBacks");
    if (!pKeyCallBacks)
        pKeyCallBacks = dlsym(RTLD_DEFAULT, "kCFLDictionaryKeyCallBacksCFLTypes");
    pValueCallBacks = dlsym(RTLD_DEFAULT, "kCFTypeDictionaryValueCallBacks");
    if (!pValueCallBacks)
        pValueCallBacks = dlsym(RTLD_DEFAULT, "kCFLDictionaryValueCallBacksCFLTypes");

    static bool ctor_logged = false;
    if (!ctor_logged) {
        ctor_logged = true;
        char cmdline[128] = {0};
        int cfd = open("/proc/self/cmdline", O_RDONLY);
        if (cfd >= 0) { read(cfd, cmdline, sizeof(cmdline) - 1); close(cfd); }
        for (int i = 0; i < (int)sizeof(cmdline) - 1; ++i)
            if (cmdline[i] == '\0' && cmdline[i+1] != '\0') cmdline[i] = ' ';

        log_msg("constructor pid=%d cmd=[%s]", (int)getpid(), cmdline);
        log_msg("constructor: ScreenCreate=%p ScreenRegister=%p StreamCreate=%p "
                "StreamSetAVCC=%p ProcessData=%p",
                orig_ScreenCreate, orig_ScreenRegister, orig_ScreenStreamCreate,
                orig_ScreenStreamSetAVCC, orig_ScreenStreamProcessData);
        log_msg("constructor: CFDictCreateMut=%p CFStrCreate=%p CFNumCreate=%p "
                "KeyCB=%p ValCB=%p",
                pCFDictionaryCreateMutable, pCFStringCreateWithCString,
                pCFNumberCreate, pKeyCallBacks, pValueCallBacks);
        log_msg("constructor: CopyDisplaysInfo=%p SessionSetup=%p InfoArrayAdd=%p "
                "ScreenCopyMain=%p CFArrayAppend=%p",
                orig_CopyDisplaysInfo, orig_SessionSetup,
                pInfoArrayAddScreenDisplay, pScreenCopyMain,
                orig_CFArrayAppendValue);
    }
}

// ---------------------------------------------------------------------------
// CF helpers
// ---------------------------------------------------------------------------

static void dump_cf_dict_depth(const char* label, CFDictionaryRef dict, int depth) {
    if (!dict || !pCFDictionaryGetCount || !pCFDictionaryGetKeysAndValues) {
        log_msg("%s: NULL or CF funcs missing", label);
        return;
    }
    if (depth > 2) {
        log_msg("%s: <max depth>", label);
        return;
    }
    CFIndex count = pCFDictionaryGetCount(dict);
    log_msg("%s: dict with %ld entries:", label, count);
    if (count <= 0 || count > 64) return;

    const void* keys[64];
    const void* vals[64];
    pCFDictionaryGetKeysAndValues(dict, keys, vals);

    for (CFIndex i = 0; i < count; i++) {
        char kbuf[128] = "<non-str-key>";
        if (keys[i] && pCFGetTypeID && pCFStringGetTypeID &&
            pCFGetTypeID(keys[i]) == pCFStringGetTypeID()) {
            pCFStringGetCString((CFStringRef)keys[i], kbuf,
                                sizeof(kbuf), kCFStringEncodingUTF8);
        }

        if (!vals[i]) {
            log_msg("  [%s] = NULL", kbuf);
            continue;
        }

        unsigned long tid = pCFGetTypeID ? pCFGetTypeID(vals[i]) : 0;
        if (pCFStringGetTypeID && tid == pCFStringGetTypeID()) {
            char vbuf[256] = {0};
            pCFStringGetCString((CFStringRef)vals[i], vbuf,
                                sizeof(vbuf), kCFStringEncodingUTF8);
            log_msg("  [%s] = \"%s\" (CFString)", kbuf, vbuf);
        } else if (pCFNumberGetTypeID && tid == pCFNumberGetTypeID()) {
            int64_t num = 0;
            pCFNumberGetValue((CFNumberRef)vals[i], kCFNumberSInt64Type, &num);
            log_msg("  [%s] = %lld (CFNumber)", kbuf, (long long)num);
        } else if (pCFDictionaryGetTypeID && tid == pCFDictionaryGetTypeID()) {
            char sublabel[160];
            snprintf(sublabel, sizeof(sublabel), "  [%s]", kbuf);
            dump_cf_dict_depth(sublabel, (CFDictionaryRef)vals[i], depth + 1);
        } else if (pCFArrayGetTypeID && tid == pCFArrayGetTypeID() &&
                   pCFArrayGetCount && pCFArrayGetValueAtIndex) {
            CFIndex acount = pCFArrayGetCount(vals[i]);
            log_msg("  [%s] = CFArray (%ld items)", kbuf, acount);
            CFIndex limit = acount > 16 ? 16 : acount;
            for (CFIndex j = 0; j < limit; j++) {
                const void* item = pCFArrayGetValueAtIndex(vals[i], j);
                if (!item) {
                    log_msg("    [%ld] = NULL", j);
                    continue;
                }
                unsigned long itid = pCFGetTypeID ? pCFGetTypeID(item) : 0;
                if (pCFDictionaryGetTypeID && itid == pCFDictionaryGetTypeID()) {
                    char itemlabel[180];
                    snprintf(itemlabel, sizeof(itemlabel), "    [%s][%ld]", kbuf, j);
                    dump_cf_dict_depth(itemlabel, (CFDictionaryRef)item, depth + 1);
                } else if (pCFStringGetTypeID && itid == pCFStringGetTypeID()) {
                    char vbuf[128] = {0};
                    pCFStringGetCString((CFStringRef)item, vbuf,
                                        sizeof(vbuf), kCFStringEncodingUTF8);
                    log_msg("    [%ld] = \"%s\" (CFString)", j, vbuf);
                } else if (pCFNumberGetTypeID && itid == pCFNumberGetTypeID()) {
                    int64_t num = 0;
                    pCFNumberGetValue((CFNumberRef)item, kCFNumberSInt64Type, &num);
                    log_msg("    [%ld] = %lld (CFNumber)", j, (long long)num);
                } else {
                    log_msg("    [%ld] = ptr=%p (typeID=%lu)", j, item, itid);
                }
            }
        } else {
            log_msg("  [%s] = ptr=%p (typeID=%lu)", kbuf, vals[i], tid);
        }
    }
}

static void dump_cf_dict(const char* label, CFDictionaryRef dict) {
    dump_cf_dict_depth(label, dict, 0);
}

static void dict_set_int64(CFMutableDictionaryRef dict,
                           const char* key_str, int64_t val) {
    CFStringRef k = pCFStringCreateWithCString(NULL, key_str, kCFStringEncodingUTF8);
    CFNumberRef v = pCFNumberCreate(NULL, kCFNumberSInt64Type, &val);
    if (k && v)
        pCFDictionarySetValue(dict, k, v);
    if (k && pCFRelease) pCFRelease(k);
    if (v && pCFRelease) pCFRelease(v);
}

static void dict_set_string(CFMutableDictionaryRef dict,
                            const char* key_str, const char* val_str) {
    CFStringRef k = pCFStringCreateWithCString(NULL, key_str, kCFStringEncodingUTF8);
    CFStringRef v = pCFStringCreateWithCString(NULL, val_str, kCFStringEncodingUTF8);
    if (k && v)
        pCFDictionarySetValue(dict, k, v);
    if (k && pCFRelease) pCFRelease(k);
    if (v && pCFRelease) pCFRelease(v);
}

// Read ScreenRef fields — all uint32_t at 4-byte offsets (from disassembly).
static void log_screen_struct(const char* tag, void* screen) {
    if (!screen) return;
    uint8_t*  p        = (uint8_t*)screen;
    uint32_t  features = *(uint32_t*)(p + 0x0C);
    uint32_t  maxFPS   = *(uint32_t*)(p + 0x10);
    uint32_t  wPx      = *(uint32_t*)(p + 0x14);
    uint32_t  hPx      = *(uint32_t*)(p + 0x18);
    uint32_t  wPhys    = *(uint32_t*)(p + 0x1C);
    uint32_t  hPhys    = *(uint32_t*)(p + 0x20);
    uint32_t  inputDev = *(uint32_t*)(p + 0x24);
    CFTypeRef uuidPtr  = *(CFTypeRef*)(p + 0x28);

    log_msg("%s ScreenRef=%p: w=%u h=%u fps=%u features=0x%x "
            "input=%u phys=%ux%u uuidPtr=%p",
            tag, screen, wPx, hPx, maxFPS, features,
            inputDev, wPhys, hPhys, uuidPtr);
}

// ============================================================================
// PLT-interposed hooks
// ============================================================================

extern "C"
OSStatus ScreenCreate(void** outScreen, CFDictionaryRef inParams) {
    resolve_symbols();
    dump_cf_dict("OEM ScreenCreate inParams", inParams);

    OSStatus err = orig_ScreenCreate ? orig_ScreenCreate(outScreen, inParams) : -1;
    log_msg("OEM ScreenCreate returned %d, *outScreen=%p",
            err, outScreen ? *outScreen : NULL);
    return err;
}

extern "C"
OSStatus ScreenRegister(void* screen) {
    resolve_symbols();

    if (!g_main_screen) {
        g_main_screen = screen;
        log_screen_struct("OEM Main", screen);
    }

    // Register the OEM main display first
    OSStatus err = orig_ScreenRegister ? orig_ScreenRegister(screen) : -1;
    log_msg("orig_ScreenRegister(%p) returned %d", screen, err);

    // Register our cluster display once, right after the main display
    if (!g_alt_registered && orig_ScreenCreate && orig_ScreenRegister
        && pCFDictionaryCreateMutable) {
        // Lazy re-resolve: CF callback structs may load after constructor
        if (!pKeyCallBacks) {
            pKeyCallBacks = dlsym(RTLD_DEFAULT, "kCFTypeDictionaryKeyCallBacks");
            if (!pKeyCallBacks)
                pKeyCallBacks = dlsym(RTLD_DEFAULT, "kCFLDictionaryKeyCallBacksCFLTypes");
        }
        if (!pValueCallBacks) {
            pValueCallBacks = dlsym(RTLD_DEFAULT, "kCFTypeDictionaryValueCallBacks");
            if (!pValueCallBacks)
                pValueCallBacks = dlsym(RTLD_DEFAULT, "kCFLDictionaryValueCallBacksCFLTypes");
        }
        log_msg("ScreenRegister: KeyCB=%p ValCB=%p (after lazy resolve)",
                pKeyCallBacks, pValueCallBacks);

        g_alt_registered = true;

        CFMutableDictionaryRef dict = pCFDictionaryCreateMutable(
            NULL, 0, pKeyCallBacks, pValueCallBacks);
        if (dict) {
            dict_set_int64(dict, "widthPixels",        400);
            dict_set_int64(dict, "heightPixels",       240);
            dict_set_int64(dict, "maxFPS",             10);
            dict_set_int64(dict, "primaryInputDevice", 0);
            dict_set_int64(dict, "features",           0x6);
            dict_set_int64(dict, "widthPhysical",      70);
            dict_set_int64(dict, "heightPhysical",     42);
            dict_set_string(dict, "uuid",
                "e1e2e3e4-e5e6-47e8-a9ea-ebecedeeeff0");

            // orig_ScreenCreate bypasses our ScreenCreate hook (direct pointer call)
            g_alt_screen = NULL;
            OSStatus create_err = orig_ScreenCreate(&g_alt_screen, dict);
            log_msg("cluster orig_ScreenCreate returned %d, altScreen=%p",
                    create_err, g_alt_screen);

            if (g_alt_screen) {
                log_screen_struct("Cluster Alt", g_alt_screen);
                // orig_ScreenRegister bypasses our ScreenRegister hook
                OSStatus reg_err = orig_ScreenRegister(g_alt_screen);
                log_msg("cluster orig_ScreenRegister(%p) returned %d",
                        g_alt_screen, reg_err);
            }

            if (pCFRelease) pCFRelease(dict);
        } else {
            log_msg("WARN: CFDictionaryCreateMutable returned NULL "
                    "(KeyCB=%p ValCB=%p)", pKeyCallBacks, pValueCallBacks);
        }
    }

    return err;
}

extern "C"
OSStatus ScreenStreamCreate(CFDictionaryRef inOptions, void** outStream) {
    resolve_symbols();
    static int stream_count = 0;
    stream_count++;
    log_msg("ScreenStreamCreate #%d: inOptions=%p outStream=%p",
            stream_count, inOptions, outStream);

    OSStatus err = orig_ScreenStreamCreate
        ? orig_ScreenStreamCreate(inOptions, outStream) : -1;
    log_msg("ScreenStreamCreate #%d returned %d, *outStream=%p",
            stream_count, err, outStream ? *outStream : NULL);
    return err;
}

extern "C"
OSStatus ScreenStreamSetAVCC(void* stream, const uint8_t* data, size_t size) {
    resolve_symbols();
    char label[64];
    snprintf(label, sizeof(label), "SetAVCC (stream=%p)", stream);
    log_hex(label, data, size);
    return orig_ScreenStreamSetAVCC
        ? orig_ScreenStreamSetAVCC(stream, data, size) : -1;
}

extern "C"
OSStatus ScreenStreamProcessData(void* stream, const uint8_t* data,
                                 size_t size, uint64_t displayTime,
                                 void* options, void* completion) {
    resolve_symbols();
    static uint32_t pkt_count   = 0;
    static size_t   total_bytes = 0;
    static uint64_t last_stat_ms = 0;

    pkt_count++;
    total_bytes += size;

    // First 12 packets: full 64-byte hex dump. After that: stats every 5 s.
    if (pkt_count <= 12) {
        char label[64];
        snprintf(label, sizeof(label), "ProcessData #%u (stream=%p)",
                 pkt_count, stream);
        log_hex(label, data, size);
    } else {
        uint64_t now_ms = get_monotonic_ms();
        if (now_ms - last_stat_ms >= 5000) {
            last_stat_ms = now_ms;
            log_msg("ProcessData stats: packets=%u total_bytes=%zu "
                    "last_stream=%p", pkt_count, total_bytes, stream);
        }
    }

    return orig_ScreenStreamProcessData
        ? orig_ScreenStreamProcessData(stream, data, size,
                                       displayTime, options, completion)
        : -1;
}

// ---------------------------------------------------------------------------
// AirPlay display info hook — inject alt screen into displays list
// ---------------------------------------------------------------------------

extern "C"
CFDictionaryRef AirPlayReceiverSessionScreen_CopyDisplaysInfo(
        void* session, OSStatus* outErr) {
    resolve_symbols();
    log_msg("CopyDisplaysInfo HOOKED session=%p outErr=%p", session, outErr);

    CFDictionaryRef result = orig_CopyDisplaysInfo
        ? orig_CopyDisplaysInfo(session, outErr) : NULL;
    log_msg("CopyDisplaysInfo orig returned %p, err=%d",
            result, outErr ? *outErr : -999);
    dump_cf_dict("CopyDisplaysInfo orig result", result);

    if (result && (!outErr || *outErr == 0))
        g_last_main_display = result;

    return result;
}

extern "C"
void CFArrayAppendValue(CFMutableArrayRef theArray, const void* value) {
    if (!orig_CFArrayAppendValue) {
        orig_CFArrayAppendValue = (fn_CFArrayAppendValue)dlsym(
            RTLD_NEXT, "CFArrayAppendValue");
    }

    // Ultra-fast path: never log, lock, or allocate for unrelated arrays
    if (!g_last_main_display || value != g_last_main_display) {
        if (orig_CFArrayAppendValue)
            orig_CFArrayAppendValue(theArray, value);
        return;
    }

    // Clear immediately to prevent re-entrancy
    g_last_main_display = NULL;

    // Append alt display FIRST, then OEM main display LAST.
    // Test: if iOS/carplayd keeps only the last entry in `displays`,
    // the stream should switch back to 800x480 (confirming slot overwrite).
    if (orig_CFArrayAppendValue && pCFDictionaryCreateMutable &&
        pCFDictionarySetValue && pCFStringCreateWithCString &&
        pCFNumberCreate && pKeyCallBacks && pValueCallBacks) {
        CFMutableDictionaryRef alt_dict = pCFDictionaryCreateMutable(
            NULL, 0, pKeyCallBacks, pValueCallBacks);
        if (alt_dict) {
            dict_set_int64(alt_dict, "widthPixels",        400);
            dict_set_int64(alt_dict, "heightPixels",       240);
            dict_set_int64(alt_dict, "widthPhysical",      70);
            dict_set_int64(alt_dict, "heightPhysical",     42);
            dict_set_int64(alt_dict, "maxFPS",             10);
            dict_set_int64(alt_dict, "primaryInputDevice", 0);
            dict_set_int64(alt_dict, "features",           0);
            dict_set_string(alt_dict, "uuid",
                "e1e2e3e4-e5e6-47e8-a9ea-ebecedeeeff0");

            orig_CFArrayAppendValue(theArray, alt_dict);
            log_msg("CFArrayAppendValue: injected alt screen FIRST into displays array=%p (alt_dict=%p)",
                    theArray, alt_dict);

            if (pCFRelease)
                pCFRelease(alt_dict);
        } else {
            log_msg("CFArrayAppendValue: WARN alt_dict creation returned NULL");
        }
    } else {
        log_msg("CFArrayAppendValue: WARN CF helpers missing, skipped injection");
    }

    // Append OEM main display LAST
    if (orig_CFArrayAppendValue) {
        orig_CFArrayAppendValue(theArray, value);
        log_msg("CFArrayAppendValue: appended OEM main display LAST (main_dict=%p)", value);
    }
}

// ---------------------------------------------------------------------------
// AirPlayReceiverSessionSetup — logging-only hook to inspect requested streams
// Signature verified from libAirPlay.so:0x18370 & caller 0xf554:
//   OSStatus AirPlayReceiverSessionSetup(session, inRequest, outResponse)
// ---------------------------------------------------------------------------

extern "C"
OSStatus AirPlayReceiverSessionSetup(
        void* session, CFDictionaryRef inRequest, CFDictionaryRef* outResponse) {
    resolve_symbols();
    log_msg("SessionSetup HOOKED session=%p inRequest=%p outResponse=%p",
            session, inRequest, outResponse);
    dump_cf_dict("SessionSetup inRequest", inRequest);

    OSStatus err = orig_SessionSetup
        ? orig_SessionSetup(session, inRequest, outResponse) : -1;
    log_msg("SessionSetup orig returned %d, *outResponse=%p",
            err, outResponse ? *outResponse : NULL);
    if (outResponse && *outResponse)
        dump_cf_dict("SessionSetup outResponse", *outResponse);

    return err;
}

