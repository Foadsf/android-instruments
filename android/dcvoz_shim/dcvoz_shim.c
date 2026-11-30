/* Interposer for ArcSoft's libdualcam_optical_zoom.so (32-bit). Same SONAME as the original, so the
 * fusion plugins bind to it; every export forwards (dcvoz_forward.S) to the original, renamed to
 * libdualcam_optical_zoom_arc.so in the same directory. ARC_DCVOZ_Process is hooked to copy both
 * camera inputs into a ring of side-by-side frames for the camera bridge's stereo mode.
 * Signatures and offsets: docs/re/note8-arcsoft-dcvoz.md. */
#define _GNU_SOURCE
#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dcvoz_shim.h"

#define TAG "InstrumentsDcvoz"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define EXPORT __attribute__((visibility("default")))
#define NSLOTS 23
#define SLOT_INIT 17
#define SLOT_PROCESS 18
#define SLOT_PREVIEW_SIZE 19
#define SLOT_UNINIT 22

/* Indexed by the slot numbers in dcvoz_forward.S. */
__attribute__((visibility("hidden"))) void *g_real[NSLOTS];
static const char *const k_names[NSLOTS] = {
    "ARC_DCIOZ_GetInputCropROI", "ARC_DCIOZ_GetMetaData", "ARC_DCIOZ_GetVersion",
    "ARC_DCIOZ_GetZoomVal", "ARC_DCIOZ_Init", "ARC_DCIOZ_Process",
    "ARC_DCIOZ_SetImageSize", "ARC_DCIOZ_SetZoomList", "ARC_DCIOZ_Uninit",
    "ARC_DCOZ_DownScaleFloat", "ARC_DCVOZ_GetResultRectBaseOnTele", "ARC_DCVOZ_GetResultRectBaseOnWide",
    "ARC_DCVOZ_GetSwitchModePassParam", "ARC_DCVOZ_GetTeleRectBaseOnResult", "ARC_DCVOZ_GetVersion",
    "ARC_DCVOZ_GetWideRectBaseOnResult", "ARC_DCVOZ_GetZoomVal", "ARC_DCVOZ_Init",
    "ARC_DCVOZ_Process", "ARC_DCVOZ_SetPreviewSize", "ARC_DCVOZ_SetSwitchModePassParam",
    "ARC_DCVOZ_SetZoomList", "ARC_DCVOZ_Uninit"};

/* ArcSoft ASVLOFFSCREEN, 32-bit layout (0x2c bytes). */
typedef struct {
    uint32_t fmt;
    int32_t w, h;
    uint8_t *plane[4];
    int32_t pitch[4];
} asvl_t;

/* Offsets in CADCPluginPreview, reached from Process's fifth argument (object + 0x168). */
#define OBJ_FROM_CAMPARAM 0x168
#define OBJ_WIDE_TYPE 0x08  /* aa_cameratype of the wide record: 2 */
#define OBJ_WIDE_Y 0x10
#define OBJ_TELE_TYPE 0x90  /* 3 */
#define OBJ_TELE_Y 0x98
#define OBJ_WIDE_TS 0x1d0
#define OBJ_TELE_TS 0x1d8
#define ASVL_NV21 0x802

static struct {
    pthread_mutex_t lock;
    stereo_ring_t ring;
    uint8_t *frame[STEREO_RING_SLOTS];
    stereo_header_t hdr[STEREO_RING_SLOTS];
    uint32_t w, h;
    int armed;
    int64_t prev_wide, prev_tele;
    uint32_t calls, invalid, fresh[4], composed, busy;
} g = {.lock = PTHREAD_MUTEX_INITIALIZER};

static int64_t now_ns(clockid_t c) {
    struct timespec t;
    clock_gettime(c, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static int fail_stub(void) { return 1; } /* MERR_UNKNOWN when the original did not load */

__attribute__((constructor)) static void dcvoz_load(void) {
    Dl_info info;
    char path[512];
    for (int i = 0; i < NSLOTS; ++i) g_real[i] = (void *)fail_stub;
    if (!dladdr((void *)&dcvoz_load, &info) || !info.dli_fname || strlen(info.dli_fname) > 400) {
        LOGE("dladdr failed: cannot locate the original");
        return;
    }
    strcpy(path, info.dli_fname);
    char *slash = strrchr(path, '/');
    strcpy(slash ? slash + 1 : path, "libdualcam_optical_zoom_arc.so");
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        LOGE("dlopen %s: %s", path, dlerror());
        return;
    }
    int found = 0;
    for (int i = 0; i < NSLOTS; ++i) {
        void *f = dlsym(h, k_names[i]);
        if (f) g_real[i] = f, ++found;
        else LOGE("missing %s", k_names[i]);
    }
    LOGI("interposer loaded %s: %d/%d symbols", path, found, NSLOTS);
}

static void log_image(const char *what, const asvl_t *a) {
    if (a) LOGI("  %s fmt %#x %dx%d pitch %d/%d planes %p/%p", what, a->fmt, a->w, a->h, a->pitch[0],
                a->pitch[1], (void *)a->plane[0], (void *)a->plane[1]);
}

static int nv21_view(const asvl_t *a, nv21_src_t *v) {
    if (!a || a->fmt != ASVL_NV21 || a->w <= 0 || a->h <= 0 || !a->plane[0] || !a->plane[1]) return -1;
    *v = (nv21_src_t){a->plane[0], a->plane[1], (uint32_t)a->w, (uint32_t)a->h, (uint32_t)a->pitch[0],
                      (uint32_t)a->pitch[1]};
    return 0;
}

static void compose(const asvl_t *wide, const asvl_t *tele, stereo_header_t *hdr) {
    nv21_src_t wv, tv;
    if (nv21_view(wide, &wv) || nv21_view(tele, &tv)) return;
    pthread_mutex_lock(&g.lock);
    int s = g.armed ? sring_claim(&g.ring) : -1;
    uint8_t *dst = s >= 0 ? g.frame[s] : NULL;
    uint32_t w = g.w, h = g.h;
    hdr->seq = g.ring.next_seq + 1; /* single producer: the number sring_commit will assign */
    if (g.armed && s < 0) ++g.busy;
    pthread_mutex_unlock(&g.lock);
    if (!dst) return;
    int rc = stereo_compose_nv21(&wv, &tv, dst, w, h, hdr);
    pthread_mutex_lock(&g.lock);
    if (rc == 0) {
        g.hdr[s] = *hdr;
        sring_commit_at(&g.ring, s, hdr->wide_ts);
        ++g.composed;
    } else {
        sring_release(&g.ring, s);
    }
    pthread_mutex_unlock(&g.lock);
}

static void on_process(const uint32_t *regs) {
    const asvl_t *wide = (const asvl_t *)regs[1], *tele = (const asvl_t *)regs[2], *dst = (const asvl_t *)regs[7];
    const uint8_t *cam = (const uint8_t *)regs[6];
    uint32_t n = ++g.calls;
    if (!cam || !wide || !tele) return (void)++g.invalid;
    const uint8_t *obj = cam - OBJ_FROM_CAMPARAM;
    int32_t wt, tt;
    void *wy, *ty;
    stereo_header_t hdr = {0};
    memcpy(&wt, obj + OBJ_WIDE_TYPE, 4), memcpy(&tt, obj + OBJ_TELE_TYPE, 4);
    memcpy(&wy, obj + OBJ_WIDE_Y, sizeof wy), memcpy(&ty, obj + OBJ_TELE_Y, sizeof ty);
    if (wt != 2 || tt != 3 || wy != (void *)wide->plane[0] || ty != (void *)tele->plane[0]) {
        if (++g.invalid <= 5) LOGE("Process %u: layout check failed (types %d/%d)", n, wt, tt);
        return;
    }
    memcpy(&hdr.wide_ts, obj + OBJ_WIDE_TS, 8), memcpy(&hdr.tele_ts, obj + OBJ_TELE_TS, 8);
    hdr.process_ts = now_ns(CLOCK_BOOTTIME);
    hdr.flags = stereo_freshness(g.prev_wide, g.prev_tele, hdr.wide_ts, hdr.tele_ts);
    g.prev_wide = hdr.wide_ts, g.prev_tele = hdr.tele_ts;
    ++g.fresh[hdr.flags & 3];
    if (n <= 8 || n % 120 == 0) {
        LOGI("Process %u: wide_ts %lld tele_ts %lld (d %lld us) boottime %lld monotonic %lld flags %u "
             "fresh both/wide/tele/none %u/%u/%u/%u composed %u busy %u",
             n, (long long)hdr.wide_ts, (long long)hdr.tele_ts, (long long)(hdr.tele_ts - hdr.wide_ts) / 1000,
             (long long)hdr.process_ts, (long long)now_ns(CLOCK_MONOTONIC), hdr.flags, g.fresh[3], g.fresh[1],
             g.fresh[2], g.fresh[0], g.composed, g.busy);
        if (n <= 2) log_image("wide", wide), log_image("tele", tele), log_image("dst", dst);
    }
    compose(wide, tele, &hdr);
}

/* Called by the HOOK forwarders before the original runs. regs: r0-r3, r4, lr, stack args. */
__attribute__((visibility("hidden"))) void dcvoz_hook(const uint32_t *regs, int slot) {
    if (slot == SLOT_PROCESS) return on_process(regs);
    if (slot == SLOT_PREVIEW_SIZE && regs[1]) {
        const int32_t *s = (const int32_t *)regs[1];
        LOGI("SetPreviewSize mode %u: %d %d %d %d %d %d %d %d %d %d", regs[2], s[0], s[1], s[2], s[3], s[4],
             s[5], s[6], s[7], s[8], s[9]);
    } else if (slot == SLOT_INIT) {
        LOGI("Init");
        g.calls = g.invalid = 0;
        memset(g.fresh, 0, sizeof g.fresh);
    } else if (slot == SLOT_UNINIT) {
        LOGI("Uninit after %u Process calls", g.calls);
        g.prev_wide = g.prev_tele = 0;
    }
}

EXPORT int instruments_dcvoz_arm(uint32_t w, uint32_t h) {
    if (w < 64 || (w & 3) || h < 2 || (h & 1) || w > 8192 || h > 8192) return -1;
    int rc = 0;
    pthread_mutex_lock(&g.lock);
    if (g.w != w || g.h != h) {
        for (int i = 0; i < STEREO_RING_SLOTS; ++i)
            if (g.ring.state[i] == SRING_READING || g.ring.state[i] == SRING_WRITING) rc = -1;
        for (int i = 0; i < STEREO_RING_SLOTS && rc == 0; ++i) {
            free(g.frame[i]);
            g.frame[i] = malloc((size_t)w * h * 3 / 2);
            if (!g.frame[i]) rc = -1;
        }
        g.w = rc ? 0 : w, g.h = rc ? 0 : h;
        if (rc == 0) sring_init(&g.ring);
    }
    g.armed = rc == 0;
    pthread_mutex_unlock(&g.lock);
    LOGI("arm %ux%u: %d", w, h, rc);
    return rc;
}

EXPORT void instruments_dcvoz_disarm(void) {
    pthread_mutex_lock(&g.lock);
    g.armed = 0;
    pthread_mutex_unlock(&g.lock);
}

EXPORT int instruments_dcvoz_acquire(int64_t ts, int64_t tol_ns, const uint8_t **frame, stereo_header_t *hdr) {
    pthread_mutex_lock(&g.lock);
    int s = sring_take_at(&g.ring, ts, tol_ns);
    if (s >= 0) *frame = g.frame[s], *hdr = g.hdr[s];
    pthread_mutex_unlock(&g.lock);
    return s;
}

EXPORT void instruments_dcvoz_release(int slot) {
    pthread_mutex_lock(&g.lock);
    sring_release(&g.ring, slot);
    pthread_mutex_unlock(&g.lock);
}
