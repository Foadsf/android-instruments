/* API the interposing libdualcam_optical_zoom.so exports to the camera bridge (same process).
 * The bridge looks these up with dlsym(RTLD_DEFAULT, ...); absent means the stock library is
 * loaded and stereo mode cannot run. Contract: docs/units/camera-bridge.md, "Stereo mode". */
#ifndef INSTRUMENTS_DCVOZ_SHIM_H
#define INSTRUMENTS_DCVOZ_SHIM_H

#include <stdint.h>

#include "instruments/stereo_pair.h"

/* Start composing each ArcSoft Process call's wide + tele inputs into W x H side-by-side NV21
 * frames. Returns 0, or -1 (bad size, out of memory, or a different size while a frame is out). */
typedef int (*dcvoz_arm_fn)(uint32_t w, uint32_t h);
/* Stop composing; frames already handed out stay valid until released. */
typedef void (*dcvoz_disarm_fn)(void);
/* The composed frame whose wide sensor timestamp is within tol_ns of ts (the HAL1 preview window
 * timestamp of the fused frame, which is the wide sensor's): returns its slot (pass to release) and
 * sets *frame and *hdr. -1: not composed yet; -2: lost (a later pair is already waiting). */
typedef int (*dcvoz_acquire_fn)(int64_t ts, int64_t tol_ns, const uint8_t **frame, stereo_header_t *hdr);
typedef void (*dcvoz_release_fn)(int slot);

#define DCVOZ_ARM "instruments_dcvoz_arm"
#define DCVOZ_DISARM "instruments_dcvoz_disarm"
#define DCVOZ_ACQUIRE "instruments_dcvoz_acquire"
#define DCVOZ_RELEASE "instruments_dcvoz_release"

#endif
