// Negative control: registered WILL_FAIL. Swapping wide and tele must change the left half; if
// this binary exits 0, the side-by-side test cannot tell the cameras apart.
#include <vector>

#include "instruments/check.hpp"
#include "instruments/stereo_pair.h"

INSTRUMENTS_TEST(swapped_inputs_must_not_look_the_same) {
    std::vector<uint8_t> wy(128 * 64, 10), ty(128 * 64, 200), vu(128 * 32, 128);
    nv21_src_t wide{wy.data(), vu.data(), 128, 64, 128, 128}, tele{ty.data(), vu.data(), 128, 64, 128, 128};
    std::vector<uint8_t> out(128 * 64 * 3 / 2);
    stereo_header_t h{};
    stereo_compose_nv21(&tele, &wide, out.data(), 128, 64, &h);  // deliberately swapped
    INSTRUMENTS_CHECK(out[40 * 128 + 10] == 10);                  // left half should be wide
}
