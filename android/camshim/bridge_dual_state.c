/* Stereo mode: keep Samsung's provider-wide ExynosCamera1DualParameters from blocking the next
 * session. Every startPreview runs clearDualCameraInformation, which sets the singleton's fallback
 * flag when the stored zoom is above 300; after the delayed zoom (301) that is any second
 * start_preview in one session (a Camera2 client's abortCaptures, flush or reconfigure). The flag
 * survives close, and while it is set checkDelayedZoomMode will not arm, so zoom=301 fails with
 * -22 and the tele never reaches ArcSoft until the provider restarts. The HAL's own exported
 * setters clear it (core/exynos_dual). RE: docs/re/note8-arcsoft-dcvoz.md. */
#define _GNU_SOURCE
#include <android/log.h>
#include <dlfcn.h>
#include <link.h>
#include <string.h>
#include <sys/system_properties.h>

#include "bridge_internal.h"
#include "instruments/exynos_dual.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "InstrumentsCameraBridge", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "InstrumentsCameraBridge", __VA_ARGS__)
#define SYM(name) "_ZN7android27ExynosCamera1DualParameters" name
/* Test hook (not persisted, gone at reboot): "1" skips the guard on restarts, so a session with a
 * restart sets fallback as the stock HAL does and the next open's recovery can be checked. */
#define KEEP_PROP "debug.instruments.stereo.keep_restart_zoom"

static struct {
    int tried;
    void *self; /* NULL: unknown build or not found; stereo then works as before (first session only) */
    exynos_dual_api_t api;
} dual;

static int find_bias(struct dl_phdr_info *info, size_t size, void *out) {
    (void)size;
    const char *name = info->dlpi_name ? strrchr(info->dlpi_name, '/') : NULL;
    if (!name || strcmp(name, "/libexynoscamera.so") != 0) return 0;
    *(uintptr_t *)out = (uintptr_t)info->dlpi_addr;
    return 1;
}

static void *dual_find(void) {
    void *lib = dlopen("libexynoscamera.so", RTLD_NOW | RTLD_NOLOAD);
    void *h = lib ? lib : RTLD_DEFAULT;
    dual.api.get_fallback = (int (*)(void *, int))dlsym(h, SYM("11getFallbackEi"));
    dual.api.set_fallback = (void (*)(void *, int, int))dlsym(h, SYM("11setFallbackEib"));
    dual.api.get_zoom = (int (*)(void *, int))dlsym(h, SYM("7getZoomEi"));
    dual.api.set_zoom = (void (*)(void *, int, int))dlsym(h, SYM("7setZoomEii"));
    if (lib) dlclose(lib); /* NOLOAD took a reference; the HAL keeps its own */
    uintptr_t bias = 0;
    if (!dual.api.get_fallback || !dual.api.set_fallback || !dual.api.get_zoom || !dual.api.set_zoom ||
        !dl_iterate_phdr(find_bias, &bias) || !bias) {
        LOGE("stereo: libexynoscamera dual-parameter symbols not found");
        return NULL;
    }
    uintptr_t fb = (uintptr_t)dual.api.get_fallback, self = 0;
    uint32_t literal = 0;
    uint8_t guard = 0;
    if ((fb & ~(uintptr_t)1) == bias + EXYNOS_DUAL_GET_FALLBACK_OFF) { /* only then are the reads in-image */
        memcpy(&literal, (const void *)(bias + EXYNOS_DUAL_LITERAL_OFF), sizeof literal);
        guard = __atomic_load_n((const uint8_t *)(bias + EXYNOS_DUAL_GUARD_OFF), __ATOMIC_ACQUIRE);
        self = exynos_dual_locate(bias, fb, literal, guard);
    }
    if (!self)
        LOGE("stereo: libexynoscamera build not the RE'd one (getFallback at bias+%#x, literal %#x, guard %u)",
             (unsigned)(fb - bias), literal, guard);
    return (void *)self;
}

/* -1 if the singleton cannot be used; else what exynos_dual_unpoison returned. */
static int dual_unpoison(const char *when, exynos_dual_report_t *r) {
    if (!dual.tried) dual.tried = 1, dual.self = dual_find();
    if (!dual.self) return -1;
    int rc = exynos_dual_unpoison(&dual.api, dual.self, r);
    if (r->fallback_before || r->zoom_before != r->zoom_after || rc)
        LOGI("stereo: dual state %s: zoom %d -> %d, fallback %d -> %d%s", when, r->zoom_before, r->zoom_after,
             r->fallback_before, r->fallback_after, rc ? " (HAL kept fallback: stereo will not arm)" : "");
    return rc;
}

void stereo_dual_before_open(bridge_t *b) {
    exynos_dual_report_t r;
    b->stereo_starts = 0;
    dual_unpoison("at open", &r);
}

int stereo_dual_before_start(bridge_t *b) {
    exynos_dual_report_t r;
    int restart = b->stereo_starts++ > 0;
    char keep[PROP_VALUE_MAX] = {0};
    __system_property_get(KEEP_PROP, keep);
    if (restart && strcmp(keep, "1") == 0) {
        LOGI("stereo: %s=1, restart left to set fallback (test hook)", KEEP_PROP);
        return -1;
    }
    if (dual_unpoison(restart ? "before restart" : "before start", &r) < 0 && !dual.self) return -1;
    /* A restart lowered the zoom the delayed zoom had stored: put it back once preview runs. */
    return restart && r.zoom_before > EXYNOS_DUAL_POISON_ZOOM ? r.zoom_before : -1;
}

void stereo_dual_after_start(bridge_t *b, int saved_zoom) {
    (void)b;
    if (saved_zoom < 0 || !dual.self || dual.api.get_zoom(dual.self, 0) != 0) return;
    dual.api.set_zoom(dual.self, 0, saved_zoom);
}
