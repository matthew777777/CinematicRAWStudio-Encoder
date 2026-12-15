// SPDX-License-Identifier: Apache-2.0
//
// craw_enc out.craw --width W --height H --bits B [--cfa RGGB] [--fps 30]
//          [--meta meta.json] frame0.raw [frame1.raw ...]
// Codec 6 (visually lossless): --noise auto|GAIN,READVAR [--black 64]
//          [--white 1023] [--quality 1.0]. GAIN and READVAR are in sample
//          units; auto measures each frame and stays lossless if it cannot.
// --preview picture.jpg stores that JPEG as the take's gallery preview.
// Each input is one row-major frame of uint16 little-endian samples; a
// sidecar with the same stem and .json extension becomes its frame JSON.
// Codec 6 frames with a step table also get "noise_model" (SPEC 2.1); hot
// pixels (SPEC 2.2) go in --meta as "sensor": {"hot_pixels": [[x, y], ...]}.
#include <craw/Writer.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: craw_enc out.craw --width W --height H --bits B "
                             "[--cfa RGGB|GRBG|GBRG|BGGR|RGB] [--fps 30] [--codec 1|2|3|4|5|6] [--noise auto|G,V] [--black B] [--white W] [--quality Q] [--meta meta.json] [--preview picture.jpg] frames.raw...\n");
        for (const craw::CodecInfo& c : craw::kCodecs)
            std::fprintf(stderr, "  --codec %u: %s\n", c.id, c.name);
        return 2;
    }
    craw::FrameDesc d;
    std::string meta = "{}";
    double fps = 30;
    std::vector<std::string> inputs;
    std::string noise = "auto";
    double black = 0, quality = 1;
    unsigned white = 0;
    std::string preview;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--width") d.width = std::stoul(next());
        else if (a == "--height") d.height = std::stoul(next());
        else if (a == "--bits") d.bitDepth = static_cast<uint8_t>(std::stoi(next()));
        else if (a == "--fps") fps = std::stod(next());
        else if (a == "--codec") d.codec = static_cast<uint8_t>(std::stoi(next()));
        else if (a == "--noise") noise = next();
        else if (a == "--black") black = std::stod(next());
        else if (a == "--white") white = std::stoul(next());
        else if (a == "--quality") quality = std::stod(next());
        else if (a == "--preview") preview = next();
        else if (a == "--cfa") {
            const std::string c = next();
            d.cfa = c == "GRBG" ? craw::Cfa::GRBG : c == "GBRG" ? craw::Cfa::GBRG
                  : c == "BGGR" ? craw::Cfa::BGGR : c == "RGB" ? craw::Cfa::RGB : craw::Cfa::RGGB;
        } else if (a == "--meta") {
            std::ifstream f(next());
            meta.assign(std::istreambuf_iterator<char>(f), {});
        } else inputs.push_back(a);
    }
    try {
        craw::Writer w(argv[1], meta, std::max(1u, std::thread::hardware_concurrency()));
        std::vector<uint16_t> raw(size_t{d.width} * d.height);
        for (size_t i = 0; i < inputs.size(); ++i) {
            std::ifstream f(inputs[i], std::ios::binary);
            f.read(reinterpret_cast<char*>(raw.data()), raw.size() * 2);
            if (!f) { std::fprintf(stderr, "short read: %s\n", inputs[i].c_str()); return 1; }
            std::string noiseJson;  // SPEC 2.1: the model behind this frame's step table
            if (d.codec == 6) {
                craw::NoiseModel m;
                bool known = true;
                if (noise == "auto") known = craw::estimateNoise(raw.data(), d.width, d, black, static_cast<uint16_t>(white), m);
                else if (std::sscanf(noise.c_str(), "%lf,%lf", &m.gain, &m.readVar) != 2) throw std::invalid_argument("bad --noise");
                craw::setNoiseSteps(d, m, black, static_cast<uint16_t>(white), known ? quality : 0);
                // --noise G,V is expected to come from a dark/flat calibration.
                if (known && d.stepCount) noiseJson = craw::noiseModelJson(m, black, noise == "auto" ? "estimated" : "measured");
                std::fprintf(stderr, known ? "frame %zu: noise gain %.5g read variance %.4g\n"
                                           : "frame %zu: noise not measurable, kept lossless\n", i, m.gain, m.readVar);
            }
            std::string frameMeta = "{}";
            const auto dot = inputs[i].rfind('.');
            if (std::ifstream side(inputs[i].substr(0, dot) + ".json"); side) frameMeta.assign(std::istreambuf_iterator<char>(side), {});
            frameMeta = craw::jsonWithMember(frameMeta, "noise_model", noiseJson);
            const auto ts = static_cast<int64_t>((i + 1) * 1e9 / fps);
            if (i == 0 && !preview.empty()) {
                std::ifstream picture(preview, std::ios::binary);
                const std::vector<uint8_t> jpeg{std::istreambuf_iterator<char>(picture), {}};
                w.addThumbnail(ts, jpeg.data(), jpeg.size());
            }
            w.addFrame(raw.data(), d.width, d, ts, frameMeta);
        }
        w.close();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "craw_enc: %s\n", e.what());
        return 1;
    }
}
