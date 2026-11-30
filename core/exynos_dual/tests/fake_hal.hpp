// A model of the parts of Samsung's dual HAL that decide whether stereo mode arms, written from
// the disassembly in docs/re/note8-arcsoft-dcvoz.md ("Stereo after the first session"):
//   checkDelayedZoomMode(301): arms only if fallback is off (and the USE_ZOOM_BTN command is set);
//   clearDualCameraInformation (each startPreview): fallback = 1 if the stored zoom > 300;
//   setFallback(false): ignored while the stored zoom > 300;
//   the delayed zoom, ~1 s after an armed start, stores zoom 301;
//   opening "20" stores zoom 0 again (default parameters), but leaves fallback as it was.
// The singleton outlives camera sessions, as on the phone; only a provider restart resets it.
// So one start per session never poisons; a second start in a session, after the delayed zoom,
// does, and every later session then fails to arm.
#pragma once

#include "instruments/exynos_dual.h"

struct FakeDual {
    int zoom = 0, fallback = 0;
    int set_fallback_calls = 0;
};

inline int fake_get_zoom(void *s, int) { return static_cast<FakeDual *>(s)->zoom; }
inline void fake_set_zoom(void *s, int, int z) { static_cast<FakeDual *>(s)->zoom = z; }
inline int fake_get_fallback(void *s, int) { return static_cast<FakeDual *>(s)->fallback; }
inline void fake_set_fallback(void *s, int, int on) {
    auto *d = static_cast<FakeDual *>(s);
    ++d->set_fallback_calls;
    if (d->zoom > EXYNOS_DUAL_POISON_ZOOM) return;  // the guard in DualParameters::setFallback
    d->fallback = on;
}

inline const exynos_dual_api_t kFakeApi = {fake_get_zoom, fake_set_zoom, fake_get_fallback, fake_set_fallback};

// One camera-2 session of the bridge in stereo mode. starts = start_preview calls in the session
// (a Camera2 client's abortCaptures or reconfigure makes the bridge stop and start again).
// unpoison: the bridge clears the singleton before the arm and around every start.
// Returns 1 if the session armed (zoom=301 accepted, both sensors fed), else 0.
inline int fake_session(FakeDual &d, int starts, bool unpoison) {
    d.zoom = 0;  // open_legacy("20"): setDefaultParameter
    if (unpoison) exynos_dual_unpoison(&kFakeApi, &d, nullptr);
    const int armed = !d.fallback;  // checkDelayedZoomMode; otherwise 301 > max-zoom 100: -22
    for (int i = 0; i < starts; ++i) {
        int saved = d.zoom;
        if (unpoison) exynos_dual_unpoison(&kFakeApi, &d, nullptr);
        if (d.zoom > EXYNOS_DUAL_POISON_ZOOM) d.fallback = 1;  // clearDualCameraInformation
        if (unpoison && i > 0 && saved > EXYNOS_DUAL_POISON_ZOOM) d.zoom = saved;  // restored after a restart
        if (armed && i == 0) d.zoom = 301;  // the delayed zoom lands about 1 s in
    }
    return armed;
}
