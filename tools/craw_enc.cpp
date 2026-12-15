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
// --noise-table FILE: a measured iso_table, one "ISO GAIN READVAR" line per
//          ISO (sample units, ISO increasing, # comments). Codec 6 frames use
//          it at the frame's "iso" (sidecar JSON, else --iso N, which is then
//          written to the frame JSON), and META gets
//          it as sensor.noise_model unless --meta already has a noise_model.
//          --noise-interp iso2 interpolates read variance in iso^2 (SPEC 2.1
//          "gain_iso_read_iso2"); linear is the default.
#include <craw/Writer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

// Measured table: "ISO GAIN READVAR" per line; '#' starts a comment.
std::vector<craw::IsoNoiseEntry> readNoiseTable(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::invalid_argument("cannot read --noise-table " + path);
    std::vector<craw::IsoNoiseEntry> table;
    for (std::string line; std::getline(f, line);) {
        line = line.substr(0, line.find('#'));
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        craw::IsoNoiseEntry e;
        char extra = 0;
        if (std::sscanf(line.c_str(), "%lf %lf %lf %c", &e.iso, &e.model.gain, &e.model.readVar, &extra) != 3)
            throw std::invalid_argument("bad --noise-table line: " + line);
        table.push_back(e);
    }
    craw::NoiseModel probe;
    if (!craw::noiseAtIso(table.data(), table.size(), table.empty() ? 0 : table[0].iso, craw::IsoInterpolation::Linear, probe))
        throw std::invalid_argument("--noise-table needs entries with increasing ISO and values >= 0");
    return table;
}

// The first "iso" member's number in frame JSON, or NaN. Does not validate.
double jsonIso(const std::string& json) {
    for (size_t at = json.find("\"iso\""); at != std::string::npos; at = json.find("\"iso\"", at + 1)) {
        size_t i = json.find_first_not_of(" \t\r\n", at + 5);
        if (i == std::string::npos || json[i] != ':') continue;
        const char* begin = json.c_str() + i + 1;
        char* end = nullptr;
        const double v = std::strtod(begin, &end);
        if (end != begin) return v;
    }
    return NAN;
}

// META with `"noise_model": model` added inside its "sensor" object (created
// when absent). Unchanged when META already names a noise_model or is not an
// object. Strings are skipped when matching braces; does not validate.
std::string metaWithSensorNoise(const std::string& meta, const std::string& model) {
    if (model.empty() || meta.find("\"noise_model\"") != std::string::npos) return meta;
    const size_t key = meta.find("\"sensor\"");
    if (key == std::string::npos) return craw::jsonWithMember(meta, "sensor", "{\"noise_model\":" + model + "}");
    const size_t open = meta.find_first_not_of(" \t\r\n:", key + 8);
    if (open == std::string::npos || meta[open] != '{') return meta;
    int depth = 0;
    bool str = false;
    for (size_t i = open; i < meta.size(); ++i) {
        const char c = meta[i];
        if (str) { if (c == '\\') ++i; else if (c == '"') str = false; continue; }
        if (c == '"') str = true;
        else if (c == '{') ++depth;
        else if (c == '}' && --depth == 0)
            return meta.substr(0, open) + craw::jsonWithMember(meta.substr(open, i + 1 - open), "noise_model", model) +
                   meta.substr(i + 1);
    }
    return meta;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: craw_enc out.craw --width W --height H --bits B "
                             "[--cfa RGGB|GRBG|GBRG|BGGR|RGB] [--fps 30] [--codec 1|2|3|4|5|6] [--noise auto|G,V] [--noise-table FILE] [--noise-interp linear|iso2] [--iso N] [--black B] [--white W] [--quality Q] [--meta meta.json] [--preview picture.jpg] frames.raw...\n");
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
    std::string preview, noiseTable;
    auto interp = craw::IsoInterpolation::Linear;
    double fixedIso = NAN;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--width") d.width = std::stoul(next());
        else if (a == "--height") d.height = std::stoul(next());
        else if (a == "--bits") d.bitDepth = static_cast<uint8_t>(std::stoi(next()));
        else if (a == "--fps") fps = std::stod(next());
        else if (a == "--codec") d.codec = static_cast<uint8_t>(std::stoi(next()));
        else if (a == "--noise") noise = next();
        else if (a == "--noise-table") noiseTable = next();
        else if (a == "--iso") fixedIso = std::stod(next());
        else if (a == "--noise-interp") {
            const std::string v = next();
            if (v != "linear" && v != "iso2") { std::fprintf(stderr, "craw_enc: --noise-interp is linear or iso2\n"); return 2; }
            interp = v == "iso2" ? craw::IsoInterpolation::ReadVarIso2 : craw::IsoInterpolation::Linear;
        }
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
        std::vector<craw::IsoNoiseEntry> table;
        if (!noiseTable.empty()) {
            table = readNoiseTable(noiseTable);
            meta = metaWithSensorNoise(meta, craw::isoTableJson(table.data(), table.size(), black, "measured", interp));
        }
        craw::Writer w(argv[1], meta, std::max(1u, std::thread::hardware_concurrency()));
        std::vector<uint16_t> raw(size_t{d.width} * d.height);
        for (size_t i = 0; i < inputs.size(); ++i) {
            std::ifstream f(inputs[i], std::ios::binary);
            f.read(reinterpret_cast<char*>(raw.data()), raw.size() * 2);
            if (!f) { std::fprintf(stderr, "short read: %s\n", inputs[i].c_str()); return 1; }
            std::string frameMeta = "{}";
            const auto dot = inputs[i].rfind('.');
            if (std::ifstream side(inputs[i].substr(0, dot) + ".json"); side) frameMeta.assign(std::istreambuf_iterator<char>(side), {});
            std::string noiseJson;  // SPEC 2.1: the model behind this frame's step table
            if (d.codec == 6) {
                craw::NoiseModel m;
                bool known = true;
                if (!table.empty()) {
                    double iso = jsonIso(frameMeta);
                    if (std::isnan(iso) && !std::isnan(fixedIso)) {  // readers evaluate the table at this iso too
                        iso = fixedIso;
                        char v[32];
                        std::snprintf(v, sizeof v, "%.9g", iso);
                        frameMeta = craw::jsonWithMember(frameMeta, "iso", v);
                    }
                    if (std::isnan(iso)) throw std::invalid_argument(inputs[i] + ": --noise-table needs the frame's iso (sidecar or --iso)");
                    known = craw::noiseAtIso(table.data(), table.size(), iso, interp, m);
                } else if (noise == "auto") known = craw::estimateNoise(raw.data(), d.width, d, black, static_cast<uint16_t>(white), m);
                else if (std::sscanf(noise.c_str(), "%lf,%lf", &m.gain, &m.readVar) != 2) throw std::invalid_argument("bad --noise");
                craw::setNoiseSteps(d, m, black, static_cast<uint16_t>(white), known ? quality : 0);
                // --noise G,V is expected to come from a dark/flat calibration.
                if (known && d.stepCount)
                    noiseJson = craw::noiseModelJson(m, black, table.empty() && noise == "auto" ? "estimated" : "measured");
                std::fprintf(stderr, known ? "frame %zu: noise gain %.5g read variance %.4g\n"
                                           : "frame %zu: noise not measurable, kept lossless\n", i, m.gain, m.readVar);
            }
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
