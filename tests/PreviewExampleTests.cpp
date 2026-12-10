// SPDX-License-Identifier: Apache-2.0
// examples/preview: colours, rotation and JPEG framing.
#include "../examples/preview/Preview.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

static void check(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }

int main() {
    try {
        // Colour: a warm-lit grey card must come out grey, blown areas white,
        // and a red patch red, for every CFA and orientation.
        for (int cfa = 0; cfa < 5; ++cfa) {
            static const int colour[5][4] = {{0, 1, 1, 2}, {1, 0, 2, 1}, {1, 2, 0, 1}, {2, 1, 1, 0}, {0, 1, 2, 3}};
            preview::PreviewDesc d;
            d.width = 400;
            d.height = 200;
            d.cfa = cfa;
            d.black = {64, 64, 64, 64};
            d.white = 1023;
            d.neutral = {0.5, 1, 0.8};
            d.maxEdge = 50;
            std::vector<uint16_t> raw(400 * 200);
            for (int y = 0; y < 200; ++y)
                for (int x = 0; x < 400; ++x) {
                    const int c = colour[cfa][(y & 1) * 2 + (x & 1)];
                    const double lit = c == 3 ? 0 : d.neutral[c] * 400;
                    const double v = x < 100 ? lit : x < 200 ? (c == 0 ? lit : lit * 0.1) : x < 300 ? (c == 3 ? 0 : 2000) : 0;
                    raw[y * 400 + x] = static_cast<uint16_t>(std::min(1023.0, 64 + v));
                }
            auto im = preview::renderPreview(raw.data(), 400, d);
            check(im.width == 50 && im.height == 25, "wrong preview size");
            const auto at = [&](int x, int y, int c) { return int(im.rgb[(y * im.width + x) * 3 + c]); };
            check(std::abs(at(5, 12, 0) - at(5, 12, 1)) <= 2 && std::abs(at(5, 12, 2) - at(5, 12, 1)) <= 2, "grey is not neutral");
            check(at(18, 12, 0) > at(18, 12, 1) + 40 && at(18, 12, 0) > at(18, 12, 2) + 40, "red is not red");
            check(at(31, 12, 0) > 250 && at(31, 12, 1) > 250 && at(31, 12, 2) > 250, "highlight is not white");
            check(at(45, 12, 1) == 0, "black is not black");
            d.orientation = 90;  // left edge of the frame goes to the top
            im = preview::renderPreview(raw.data(), 400, d);
            check(im.width == 25 && im.height == 50 && at(12, 18, 0) > at(12, 18, 1) + 40 && at(12, 45, 1) == 0, "wrong rotation");
            const auto jpeg = preview::encodeJpeg(im);
            check(jpeg.size() > 600 && jpeg[0] == 0xFF && jpeg[1] == 0xD8 && jpeg[jpeg.size() - 1] == 0xD9, "bad JPEG");
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
