// SPDX-License-Identifier: Apache-2.0
//
// Example: a one-frame take with a gallery preview made from its RAW samples.
//   write_preview frame.raw WIDTH HEIGHT BITS BLACK WHITE out.craw      (RGGB, uint16 LE)
//
// The take gets both preview forms: a JPEG and the same RGB values as CRAW Dense. If your app already has a small
// RGB picture, skip renderPreview; if it has a JPEG encoder, skip encodeJpeg.
#include "Preview.h"

#include <craw/Writer.h>

#include <cstdio>
#include <exception>
#include <fstream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 8) {
        std::fprintf(stderr, "usage: write_preview frame.raw WIDTH HEIGHT BITS BLACK WHITE out.craw\n");
        return 2;
    }
    try {
        craw::FrameDesc d;
        d.width = std::stoul(argv[2]);
        d.height = std::stoul(argv[3]);
        d.bitDepth = static_cast<uint8_t>(std::stoi(argv[4]));
        d.codec = 3;
        std::vector<uint16_t> raw(size_t{d.width} * d.height);
        if (!std::ifstream(argv[1], std::ios::binary).read(reinterpret_cast<char*>(raw.data()), raw.size() * 2)) {
            std::fprintf(stderr, "short read: %s\n", argv[1]);
            return 1;
        }

        preview::PreviewDesc p;  // also takes white balance, colour matrix, rotation and lens shading
        p.width = d.width;
        p.height = d.height;
        p.black.fill(std::stod(argv[5]));
        p.white = std::stod(argv[6]);
        const preview::PreviewImage image = preview::renderPreview(raw.data(), d.width, p);
        const std::vector<uint8_t> jpeg = preview::encodeJpeg(image);
        const std::vector<uint8_t> rgb = craw::encodeThumbnail(image.rgb.data(), image.width, image.height);

        craw::Writer w(argv[7], "{}");
        w.addThumbnail(0, jpeg.data(), jpeg.size());  // before the first frame, JPEG first
        w.addThumbnail(0, rgb.data(), rgb.size());
        w.addFrame(raw.data(), d.width, d, 0);
        w.close();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "write_preview: %s\n", e.what());
        return 1;
    }
}
