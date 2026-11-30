#include "fake_hal.hpp"
#include "instruments/check.hpp"

namespace {
constexpr uintptr_t kBase = 0xe1000000u;
}

INSTRUMENTS_TEST(locate_accepts_only_the_reed_build_once_constructed) {
    const uintptr_t fb = kBase + EXYNOS_DUAL_GET_FALLBACK_OFF + 1;  // Thumb bit from dlsym
    INSTRUMENTS_CHECK(exynos_dual_locate(kBase, fb, EXYNOS_DUAL_LITERAL, 1) == kBase + 0x162a38u);
    INSTRUMENTS_CHECK(exynos_dual_locate(kBase, fb + 4, EXYNOS_DUAL_LITERAL, 1) == 0);      // other build
    INSTRUMENTS_CHECK(exynos_dual_locate(kBase, fb, EXYNOS_DUAL_LITERAL + 2, 1) == 0);      // other build
    INSTRUMENTS_CHECK(exynos_dual_locate(kBase, fb, EXYNOS_DUAL_LITERAL, 0) == 0);          // not constructed
    INSTRUMENTS_CHECK(exynos_dual_locate(0, fb - kBase, EXYNOS_DUAL_LITERAL, 1) == 0);       // no base
}

INSTRUMENTS_TEST(the_literal_resolves_to_the_instance_offset) {
    // Thumb "ldr r0, [pc, #0x48]; add r0, pc" at 0x99dd4: pc reads as 0x99dd6 + 4.
    INSTRUMENTS_CHECK(0x99ddau + EXYNOS_DUAL_LITERAL == EXYNOS_DUAL_INSTANCE_OFF);
}

INSTRUMENTS_TEST(unpoison_lowers_zoom_before_clearing_fallback) {
    FakeDual d;
    d.zoom = 301, d.fallback = 1;
    exynos_dual_report_t r{};
    INSTRUMENTS_CHECK(exynos_dual_unpoison(&kFakeApi, &d, &r) == 0);
    INSTRUMENTS_CHECK(r.zoom_before == 301 && r.fallback_before == 1);
    INSTRUMENTS_CHECK(r.zoom_after == 0 && r.fallback_after == 0 && d.fallback == 0);
}

INSTRUMENTS_TEST(unpoison_leaves_a_clean_singleton_alone) {
    FakeDual d;
    d.zoom = 120;
    exynos_dual_report_t r{};
    INSTRUMENTS_CHECK(exynos_dual_unpoison(&kFakeApi, &d, &r) == 0);
    INSTRUMENTS_CHECK(d.zoom == 120 && d.set_fallback_calls == 0);
}

INSTRUMENTS_TEST(unpoison_reports_a_flag_the_hal_keeps) {
    FakeDual d;
    d.fallback = 1;
    exynos_dual_api_t stuck = kFakeApi;
    stuck.set_fallback = [](void *, int, int) {};  // e.g. the sync-type lock byte is set
    exynos_dual_report_t r{};
    INSTRUMENTS_CHECK(exynos_dual_unpoison(&stuck, &d, &r) == -1 && r.fallback_after == 1);
}

INSTRUMENTS_TEST(model_reproduces_the_phone_without_the_fix) {
    // 2026-11-30 on the phone: probe sessions (one start) kept working; after a HoloScan scan
    // (two starts in one session) the next session got zoom=301 -22 and no frames.
    FakeDual d;
    INSTRUMENTS_CHECK(fake_session(d, 1, false) == 1);
    INSTRUMENTS_CHECK(fake_session(d, 1, false) == 1);
    INSTRUMENTS_CHECK(fake_session(d, 2, false) == 1);
    INSTRUMENTS_CHECK(fake_session(d, 1, false) == 0);
    INSTRUMENTS_CHECK(fake_session(d, 1, false) == 0);  // stays broken until a provider restart
}

INSTRUMENTS_TEST(with_unpoison_back_to_back_sessions_all_arm) {
    FakeDual d;
    for (int s = 0; s < 6; ++s) INSTRUMENTS_CHECK(fake_session(d, 1 + (s % 3), true) == 1);
    INSTRUMENTS_CHECK(d.fallback == 0);
}

INSTRUMENTS_TEST(with_unpoison_an_already_poisoned_provider_recovers) {
    FakeDual d;
    d.fallback = 1;  // left by a session under an older shim
    INSTRUMENTS_CHECK(fake_session(d, 1, true) == 1);
    INSTRUMENTS_CHECK(fake_session(d, 2, true) == 1);
    INSTRUMENTS_CHECK(fake_session(d, 1, true) == 1);
}
