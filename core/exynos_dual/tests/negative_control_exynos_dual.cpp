// Negative control: registered WILL_FAIL. Clearing fallback without first lowering the stored zoom
// is what setFallback(false) ignores on the phone. If this binary exits 0, the fake HAL does not
// model that guard and the zoom-first order in exynos_dual_unpoison is untested.
#include "fake_hal.hpp"
#include "instruments/check.hpp"

INSTRUMENTS_TEST(fallback_only_reset_must_not_recover_a_poisoned_singleton) {
    FakeDual d;
    d.zoom = 301, d.fallback = 1;
    fake_set_fallback(&d, 0, 0);
    INSTRUMENTS_CHECK(d.fallback == 0);
}
