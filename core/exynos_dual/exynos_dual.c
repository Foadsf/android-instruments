#include "instruments/exynos_dual.h"

#include <stddef.h>

uintptr_t exynos_dual_locate(uintptr_t bias, uintptr_t get_fallback, uint32_t literal, uint8_t guard) {
    if (!bias || (get_fallback & ~(uintptr_t)1) != bias + EXYNOS_DUAL_GET_FALLBACK_OFF) return 0;
    if (literal != EXYNOS_DUAL_LITERAL || !(guard & 1)) return 0;
    return bias + EXYNOS_DUAL_INSTANCE_OFF;
}

int exynos_dual_unpoison(const exynos_dual_api_t *api, void *self, exynos_dual_report_t *r) {
    exynos_dual_report_t local;
    if (!r) r = &local;
    r->zoom_before = r->zoom_after = api->get_zoom(self, 0);
    r->fallback_before = r->fallback_after = api->get_fallback(self, 0) != 0;
    if (r->zoom_before > EXYNOS_DUAL_POISON_ZOOM) {
        api->set_zoom(self, 0, 0);
        r->zoom_after = api->get_zoom(self, 0);
    }
    if (r->fallback_before) {
        api->set_fallback(self, 0, 0);
        r->fallback_after = api->get_fallback(self, 0) != 0;
    }
    return r->fallback_after ? -1 : 0;
}
