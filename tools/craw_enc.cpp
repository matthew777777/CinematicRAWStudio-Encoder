// SPDX-License-Identifier: Apache-2.0
//
// craw_enc out.craw --width W --height H --bits B [--cfa RGGB] [--fps 30]
//          [--meta meta.json] frame0.raw [frame1.raw ...]
// Codec 6 (visually lossless): --noise auto|GAIN,READVAR [--black 64]
//          [--white 1023] [--quality 1.0]. GAIN and READVAR are in sample
//          units; auto measures each frame and stays lossless if it cannot.
// A small preview JPEG for galleries is embedded unless --no-preview is given.
// Each input is one row-major frame of uint16 little-endian samples; a
// sidecar with the same stem and .json extension becomes its frame JSON.
#include <craw/Preview.h>
#include <craw/Writer.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// First `n` numbers after "key" in flat JSON such as "blackLevel":[64,64,64,64].
static std::vector<double> numbersAfter(const std::string& json, const char* key, size_t n) {
    std::vector<double> out;
    size_t at = json.find("\"" + std::string(key) + "\"");
    if (at == std::string::npos) return out;
    at = json.find(':', at);
    while (at != std::string::npos && out.size() < n && ++at < json.size()) {
        const char c = json[at];
        if (c == ']' || c == '}' || c == '"') break;
        if (c != '-' && !std::isdigit(static_cast<unsigned char>(c))) continue;
        char* end = nullptr;
        out.push_back(std::strtod(json.c_str() + at, &end));
        at = static_cast<size_t>(end - json.c_str()) - 1;
    }
    return out;
}

// Preview for galleries, from the levels given by option or metadata.
static std::vector<uint8_t> makePreview(const std::vector<uint16_t>& raw, const craw::FrameDesc& d, double black,
                                        unsigned white, const std::string& meta, const std::string& frameMeta) {
    craw::PreviewDesc p;
    p.width = d.width;
    p.height = d.height;
    p.cfa = static_cast<int>(d.cfa);
    auto levels = numbersAfter(meta, "blackLevel", 4);
    if (levels.empty()) levels = numbersAfter(meta, "black_level", 4);
    if (levels.size() == 4) std::copy(levels.begin(), levels.end(), p.black.begin());
    else p.black.fill(levels.empty() ? 0 : levels[0]);
    if (black > 0) p.black.fill(black);
    auto top = numbersAfter(meta, "whiteLevel", 1);
    if (top.empty()) top = numbersAfter(meta, "white_level", 1);
    p.white = white ? white : top.empty() ? (1u << d.bitDepth) - 1 : top[0];
    if (const auto n = numbersAfter(frameMeta, "asShotNeutral", 3); n.size() == 3) std::copy(n.begin(), n.end(), p.neutral.begin());
    if (const auto m = numbersAfter(meta, "colorMatrix1", 9); m.size() == 9) std::copy(m.begin(), m.end(), p.colorMatrix.begin());
    if (const auto o = numbersAfter(meta, "orientation", 1); !o.empty()) p.orientation = static_cast<int>(o[0]);
    return craw::encodeJpeg(craw::renderPreview(raw.data(), d.width, p));
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: craw_enc out.craw --width W --height H --bits B "
                             "[--cfa RGGB|GRBG|GBRG|BGGR|RGB] [--fps 30] [--codec 1|2|3|4|5|6] [--noise auto|G,V] [--black B] [--white W] [--quality Q] [--meta meta.json] [--no-preview] frames.raw...\n");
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
    bool preview = true;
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
        else if (a == "--no-preview") preview = false;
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
            if (d.codec == 6) {
                craw::NoiseModel m;
                bool known = true;
                if (noise == "auto") known = craw::estimateNoise(raw.data(), d.width, d, black, static_cast<uint16_t>(white), m);
                else if (std::sscanf(noise.c_str(), "%lf,%lf", &m.gain, &m.readVar) != 2) throw std::invalid_argument("bad --noise");
                craw::setNoiseSteps(d, m, black, static_cast<uint16_t>(white), known ? quality : 0);
                std::fprintf(stderr, known ? "frame %zu: noise gain %.5g read variance %.4g\n"
                                           : "frame %zu: noise not measurable, kept lossless\n", i, m.gain, m.readVar);
            }
            std::string frameMeta = "{}";
            const auto dot = inputs[i].rfind('.');
            if (std::ifstream side(inputs[i].substr(0, dot) + ".json"); side) frameMeta.assign(std::istreambuf_iterator<char>(side), {});
            const auto ts = static_cast<int64_t>((i + 1) * 1e9 / fps);
            if (i == 0 && preview) {
                const auto jpeg = makePreview(raw, d, black, white, meta, frameMeta);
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
