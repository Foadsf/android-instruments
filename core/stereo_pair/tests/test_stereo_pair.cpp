#include <cstring>
#include <vector>

#include "instruments/check.hpp"
#include "instruments/stereo_pair.h"

namespace {
// An NV21 source whose luma encodes its own coordinates: Y = (x + 3y) & 0xff, VU = tag.
struct Src {
    std::vector<uint8_t> y, vu;
    nv21_src_t v{};
    Src(uint32_t w, uint32_t h, uint32_t stride, uint8_t tag) : y(stride * h), vu(stride * h / 2, tag) {
        for (uint32_t r = 0; r < h; ++r)
            for (uint32_t c = 0; c < w; ++c) y[r * stride + c] = uint8_t(c + 3 * r);
        v = {y.data(), vu.data(), w, h, stride, stride};
    }
};
}  // namespace

INSTRUMENTS_TEST(compose_puts_centre_crops_side_by_side_in_native_pixels) {
    Src wide(200, 120, 208, 10), tele(160, 100, 160, 20);
    const uint32_t W = 256, H = 100;
    std::vector<uint8_t> out(W * H * 3 / 2, 0xee);
    stereo_header_t h{};
    INSTRUMENTS_CHECK(stereo_compose_nv21(&wide.v, &tele.v, out.data(), W, H, &h) == 0);
    // wide 200x120 into a 128x100 half: crop origin (36, 10); tele 160x100: (16, 0).
    INSTRUMENTS_CHECK(h.wide_x == 36 && h.wide_y == 10 && h.tele_x == 16 && h.tele_y == 0);
    INSTRUMENTS_CHECK(h.half_w == 128 && h.half_h == 100 && h.wide_w == 200 && h.tele_h == 100);
    const uint32_t r = 50, c = 70;  // a pixel well away from the header in row 0
    INSTRUMENTS_CHECK(out[r * W + c] == (((c + 36) + 3 * (r + 10)) & 0xffu));
    INSTRUMENTS_CHECK(out[r * W + 128 + c] == (((c + 16) + 3 * r) & 0xffu));
    INSTRUMENTS_CHECK(out[W * H + 10 * W + 5] == 10 && out[W * H + 10 * W + 128 + 5] == 20);
}

INSTRUMENTS_TEST(small_source_is_centred_on_black) {
    Src wide(64, 40, 64, 1), tele(128, 80, 128, 2);
    const uint32_t W = 128, H = 80;  // halves 64x80: wide is 16 rows short at top and bottom
    std::vector<uint8_t> out(W * H * 3 / 2, 0xee);
    stereo_header_t h{};
    INSTRUMENTS_CHECK(stereo_compose_nv21(&wide.v, &tele.v, out.data(), W, H, &h) == 0);
    INSTRUMENTS_CHECK(h.wide_y == 0 && out[5 * W + 10] == 0 && out[79 * W + 10] == 0);
    INSTRUMENTS_CHECK(out[20 * W + 10] == uint8_t(10 + 3 * 0));
    INSTRUMENTS_CHECK(out[W * H + 2 * W + 10] == 128);  // chroma of the black band
}

INSTRUMENTS_TEST(header_round_trips_and_sits_in_luma_row_zero) {
    Src wide(128, 64, 128, 1), tele(128, 64, 128, 2);
    std::vector<uint8_t> out(128 * 64 * 3 / 2);
    stereo_header_t h{};
    h.seq = 7;
    h.flags = STEREO_WIDE_FRESH | STEREO_TELE_FRESH;
    h.wide_ts = 123456789012345LL;
    h.tele_ts = -5;
    h.process_ts = 1LL << 40;
    INSTRUMENTS_CHECK(stereo_compose_nv21(&wide.v, &tele.v, out.data(), 128, 64, &h) == 0);
    stereo_header_t g{};
    INSTRUMENTS_CHECK(stereo_header_read(out.data(), &g) == 0);
    INSTRUMENTS_CHECK(g.seq == 7 && g.flags == 3 && g.wide_ts == h.wide_ts && g.tele_ts == -5);
    INSTRUMENTS_CHECK(g.process_ts == (1LL << 40) && g.half_w == 64 && g.tele_w == 128);
    out[20] ^= 1;  // one flipped bit in the timestamps
    INSTRUMENTS_CHECK(stereo_header_read(out.data(), &g) == -1);
}

INSTRUMENTS_TEST(compose_rejects_bad_sizes) {
    Src a(64, 64, 64, 1), odd(63, 64, 64, 1);
    std::vector<uint8_t> out(128 * 64 * 2);
    stereo_header_t h{};
    INSTRUMENTS_CHECK(stereo_compose_nv21(&odd.v, &a.v, out.data(), 128, 64, &h) == -1);
    INSTRUMENTS_CHECK(stereo_compose_nv21(&a.v, &a.v, out.data(), 130, 64, &h) == -1);  // W % 4
    INSTRUMENTS_CHECK(stereo_compose_nv21(&a.v, &a.v, out.data(), 32, 64, &h) == -1);   // header > row
    INSTRUMENTS_CHECK(stereo_compose_nv21(&a.v, nullptr, out.data(), 128, 64, &h) == -1);
}

INSTRUMENTS_TEST(freshness_needs_a_changed_nonzero_timestamp) {
    INSTRUMENTS_CHECK(stereo_freshness(1, 2, 3, 4) == (STEREO_WIDE_FRESH | STEREO_TELE_FRESH));
    INSTRUMENTS_CHECK(stereo_freshness(1, 2, 3, 2) == STEREO_WIDE_FRESH);  // tele stale: sync type 1
    INSTRUMENTS_CHECK(stereo_freshness(1, 2, 1, 4) == STEREO_TELE_FRESH);
    INSTRUMENTS_CHECK(stereo_freshness(0, 0, 0, 0) == 0);
}

INSTRUMENTS_TEST(ring_hands_over_the_newest_and_drops_older) {
    stereo_ring_t r;
    sring_init(&r);
    int a = sring_claim(&r), b;
    INSTRUMENTS_CHECK(sring_commit(&r, a) == 1);
    b = sring_claim(&r);
    INSTRUMENTS_CHECK(b != a && sring_commit(&r, b) == 2);
    INSTRUMENTS_CHECK(sring_take_newest(&r) == b);
    INSTRUMENTS_CHECK(r.state[a] == SRING_FREE);  // older ready pair dropped
    INSTRUMENTS_CHECK(sring_take_newest(&r) == -1);
    sring_release(&r, b);
    INSTRUMENTS_CHECK(r.state[b] == SRING_FREE);
}

INSTRUMENTS_TEST(ring_take_at_matches_by_timestamp) {
    stereo_ring_t r;
    sring_init(&r);
    int a = sring_claim(&r);
    sring_commit_at(&r, a, 1000);
    int b = sring_claim(&r);
    sring_commit_at(&r, b, 1033);
    int c = sring_claim(&r);
    sring_commit_at(&r, c, 1066);
    INSTRUMENTS_CHECK(sring_take_at(&r, 1034, 2) == b);  // a is older than any frame to come: dropped
    INSTRUMENTS_CHECK(r.state[a] == SRING_FREE);
    INSTRUMENTS_CHECK(r.state[c] == SRING_READY);  // a newer pair is kept for its own frame
    sring_release(&r, b);
    INSTRUMENTS_CHECK(sring_take_at(&r, 1050, 2) == -2);  // that frame's pair is lost; c stays
    INSTRUMENTS_CHECK(r.state[c] == SRING_READY);
    INSTRUMENTS_CHECK(sring_take_at(&r, 1066, 2) == c);
    INSTRUMENTS_CHECK(sring_take_at(&r, 1099, 2) == -1);  // nothing ready yet
}

INSTRUMENTS_TEST(ring_reclaims_oldest_ready_but_never_a_slot_being_read) {
    stereo_ring_t r;
    sring_init(&r);
    for (int i = 0; i < STEREO_RING_SLOTS; ++i) sring_commit(&r, sring_claim(&r));
    int reading = sring_take_newest(&r);  // frees the other three
    for (int i = 0; i < STEREO_RING_SLOTS - 1; ++i) sring_commit(&r, sring_claim(&r));
    int s = sring_claim(&r);  // all others ready: the oldest of them is reused
    INSTRUMENTS_CHECK(s >= 0 && s != reading);
    INSTRUMENTS_CHECK(r.seq[s] == STEREO_RING_SLOTS + 1);
    for (int i = 0; i < STEREO_RING_SLOTS; ++i) r.state[i] = (uint8_t)(i == reading ? SRING_READING : SRING_WRITING);
    INSTRUMENTS_CHECK(sring_claim(&r) == -1);
}
