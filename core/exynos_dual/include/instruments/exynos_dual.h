/* Samsung's HAL1 dual camera keeps one ExynosCamera1DualParameters for the whole life of the
 * camera provider. Its "fallback" flag, once set, makes every later open of dual mode "20" ignore
 * the delayed-zoom arm that stereo mode relies on (zoom=301 is then rejected with -22 and the tele
 * never reaches ArcSoft). This unit holds the pieces that do not need a phone: where the singleton
 * is in the one RE'd libexynoscamera.so build, and the order of calls that clears the flag.
 * RE and evidence: docs/re/note8-arcsoft-dcvoz.md, "Stereo after the first session". */
#ifndef INSTRUMENTS_EXYNOS_DUAL_H
#define INSTRUMENTS_EXYNOS_DUAL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* LineageOS 20 /system/lib/libexynoscamera.so for the SM-N950F, sha256 2bb3a0be...a60cbf. Link-time
 * addresses: the library's first PT_LOAD is at 0x4000, so runtime = load bias + these (the bias is
 * dl_iterate_phdr's dlpi_addr, not dladdr's dli_fbase, which is 0x4000 higher). */
#define EXYNOS_DUAL_GET_FALLBACK_OFF 0x98002u /* ExynosCamera1DualParameters::getFallback(int) */
#define EXYNOS_DUAL_LITERAL_OFF 0x99e20u      /* singleton getter: literal pool word of "return &obj" */
#define EXYNOS_DUAL_LITERAL 0x000c8c5eu       /* add r0, pc at 0x99dd6 (+4) -> 0x162a38 */
#define EXYNOS_DUAL_GUARD_OFF 0x16b778u       /* function-local static guard, bit 0 = constructed */
#define EXYNOS_DUAL_INSTANCE_OFF 0x162a38u    /* the ExynosCamera1DualParameters object */
/* clearDualCameraInformation (every startPreview) sets fallback when the stored zoom exceeds this,
 * and setFallback(false) refuses while it does. */
#define EXYNOS_DUAL_POISON_ZOOM 300

/* The singleton's address for a library with load bias `bias`, given what the caller read there:
 * getFallback's dlsym address (Thumb bit allowed), the literal word and the guard byte.
 * 0 if any of them does not match the RE'd build or the object is not constructed yet. */
uintptr_t exynos_dual_locate(uintptr_t bias, uintptr_t get_fallback, uint32_t literal, uint8_t guard);

/* The HAL's own exported member functions (this in r0), so its lock and log lines are used. */
typedef struct {
    int (*get_zoom)(void *self, int cam);
    void (*set_zoom)(void *self, int cam, int zoom);
    int (*get_fallback)(void *self, int cam);
    void (*set_fallback)(void *self, int cam, int on);
} exynos_dual_api_t;

typedef struct {
    int zoom_before, fallback_before; /* as found */
    int zoom_after, fallback_after;   /* after exynos_dual_unpoison */
} exynos_dual_report_t;

/* Brings the singleton back to its post-restart state for the next arm or startPreview: stored
 * zoom to 0 if it is above EXYNOS_DUAL_POISON_ZOOM (first: setFallback(false) refuses otherwise),
 * then fallback off. 0 when fallback ends off, -1 when the HAL kept it on. */
int exynos_dual_unpoison(const exynos_dual_api_t *api, void *self, exynos_dual_report_t *r);

#ifdef __cplusplus
}
#endif

#endif
