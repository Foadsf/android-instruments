/* Stereo mode (persist.instruments.camera.bridge_mode=stereo): Samsung dual mode "20" with both
 * sensors forced to run, and each framework frame filled with the next wide | tele pair the
 * interposing libdualcam_optical_zoom.so (android/dcvoz_shim) composed from ArcSoft's Process
 * inputs. The fused preview frame's window timestamp equals the wide sensor timestamp of its Process
 * call, so each fused frame is replaced by its own pair; the fused image itself is discarded.
 * Contract: docs/units/camera-bridge.md, "Stereo mode"; RE: docs/re/note8-arcsoft-dcvoz.md. */
#define _GNU_SOURCE
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>

#include "../dcvoz_shim/dcvoz_shim.h"
#include "bridge_gralloc1.h"
#include "bridge_internal.h"
#include "instruments/yuv_copy.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "InstrumentsCameraBridge", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "InstrumentsCameraBridge", __VA_ARGS__)

/* Samsung HAL1 sendCommand USE_ZOOM_BTN (ExynosCamera::sendCommand, jump-table case 0x731 + 3):
 * arg1 = 1 arms delayed zoom; a following zoom=301 then holds both sensors streaming (sync type 2). */
#define CMD_USE_ZOOM_BTN 0x734
#define STEREO_ZOOM "301"
#define PAIR_WAIT_MS 20 /* Process runs before the fused output: a pair is normally already there */
#define PAIR_TOLERANCE_NS 2000000 /* observed: window timestamp == wide sensor timestamp */
#define STEREO_FPS "30000,30000" /* fixed rate: AE may not stretch exposure below 30 fps */

static struct {
    dcvoz_arm_fn arm;
    dcvoz_disarm_fn disarm;
    dcvoz_acquire_fn acquire;
    dcvoz_release_fn release;
} api;

int stereo_open(bridge_t *b, int (*set)(bridge_t *, const char *, const char *)) {
    api.arm = (dcvoz_arm_fn)dlsym(RTLD_DEFAULT, DCVOZ_ARM);
    api.disarm = (dcvoz_disarm_fn)dlsym(RTLD_DEFAULT, DCVOZ_DISARM);
    api.acquire = (dcvoz_acquire_fn)dlsym(RTLD_DEFAULT, DCVOZ_ACQUIRE);
    api.release = (dcvoz_release_fn)dlsym(RTLD_DEFAULT, DCVOZ_RELEASE);
    if (!api.arm || !api.disarm || !api.acquire || !api.release) {
        LOGE("stereo: interposer not loaded (set persist.instruments.camera.plugin_dir to its directory)");
        return -ENODEV;
    }
    stereo_dual_before_open(b); /* a fallback flag left by an earlier session blocks the arm below */
    int rc = b->hal1->ops->send_command(b->hal1, CMD_USE_ZOOM_BTN, 1, 0);
    int zr = set(b, "zoom", STEREO_ZOOM);
    int fr = set(b, "preview-fps-range", STEREO_FPS);
    LOGI("stereo: USE_ZOOM_BTN %d, zoom=%s %d, preview-fps-range=%s %d", rc, STEREO_ZOOM, zr, STEREO_FPS, fr);
    return 0;
}

int stereo_arm(bridge_t *b, uint32_t w, uint32_t h) {
    (void)b;
    return api.arm && api.arm(w, h) == 0 ? 0 : -EINVAL;
}

void stereo_close(bridge_t *b) {
    (void)b;
    if (api.disarm) api.disarm();
}

static void sleep_ms(int ms) {
    struct timespec t = {0, ms * 1000000L};
    nanosleep(&t, NULL);
}

/* The pair of the fused frame with window timestamp ts (the wide sensor's); -1 if lost or late. */
static int take_pair(int64_t ts, const uint8_t **frame, stereo_header_t *hdr) {
    for (int waited = 0; waited <= PAIR_WAIT_MS; waited += 2) {
        int slot = api.acquire(ts, PAIR_TOLERANCE_NS, frame, hdr);
        if (slot >= 0 || slot == -2) return slot;
        sleep_ms(2);
    }
    return -1;
}

int stereo_copy_to(bridge_t *b, buffer_handle_t *fw, const camera3_stream_t *s, int64_t *ts) {
    const uint8_t *frame = NULL;
    stereo_header_t hdr;
    int slot = take_pair(*ts, &frame, &hdr);
    if (slot < 0) {
        pthread_mutex_lock(&b->lock);
        int lost = ++b->stereo_lost;
        pthread_mutex_unlock(&b->lock);
        if (lost <= 8 || lost % 100 == 0)
            LOGI("stereo: no pair for window_ts %lld (%s; %d so far)", (long long)*ts, slot == -2 ? "lost" : "late",
                 lost);
        return -EAGAIN;
    }
    pthread_mutex_lock(&b->lock);
    int n = b->tele_frames++;
    pthread_mutex_unlock(&b->lock);
    yuv_image_t si, di;
    int rc = yuv_describe_nv21((uint8_t *)frame, s->width, s->height, &si) == 0 ? 0 : -EINVAL;
    if (rc == 0) rc = gr1_lock_ycbcr(*fw, s->width, s->height, &di);
    if (rc == 0) {
        rc = yuv420_copy(&si, &di, s->width, s->height) == 0 ? 0 : -EINVAL;
        if (rc == 0) bridge_dump_maybe(n, &di, s->width, s->height);
        gr1_unlock(*fw);
    }
    api.release(slot);
    if (n < 3 || n % 30 == 0)
        LOGI("stereo frame %d: seq %u flags %u wide_ts %lld tele_ts %lld (d %lld us) window_ts %lld", n, hdr.seq,
             hdr.flags, (long long)hdr.wide_ts, (long long)hdr.tele_ts,
             (long long)(hdr.tele_ts - hdr.wide_ts) / 1000, (long long)*ts);
    if (hdr.wide_ts > 0) *ts = hdr.wide_ts; /* window timestamps are CLOCK_MONOTONIC; sensor ones BOOTTIME */
    return rc;
}
