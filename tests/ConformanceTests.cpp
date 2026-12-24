// SPDX-License-Identifier: Apache-2.0
//
// Encodes every golden vector from CinematicRAWStudio-Spec/vectors and checks
// the payload is byte-identical to the reference implementation's.
#include <craw/AutoCodec.h>
#include <craw/Encoder.h>
#include <craw/Writer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <regex>
#include <string>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

static std::vector<uint8_t> slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

static int fieldInt(const std::string& obj, const char* key) {
    std::smatch m;
    std::regex re(std::string("\"") + key + "\": (\\d+)");
    return std::regex_search(obj, m, re) ? std::stoi(m[1]) : -1;
}

int main(int argc, char** argv) {
    const fs::path dir = argc > 1 ? argv[1] : CRAW_VECTORS_DIR;
    const auto manifestBytes = slurp(dir / "manifest.json");
    const std::string manifest(manifestBytes.begin(), manifestBytes.end());
    std::regex objRe(R"(\{[^{}]*\})");
    int failures = 0, cases = 0;
    for (auto it = std::sregex_iterator(manifest.begin(), manifest.end(), objRe);
         it != std::sregex_iterator(); ++it) {
        const std::string obj = it->str();
        std::smatch m;
        std::regex_search(obj, m, std::regex(R"re("name": "([^"]+)")re"));
        const std::string name = m[1];
        craw::FrameDesc d;
        d.width = fieldInt(obj, "width");
        d.height = fieldInt(obj, "height");
        d.bitDepth = static_cast<uint8_t>(fieldInt(obj, "bit_depth"));
        d.cfa = static_cast<craw::Cfa>(fieldInt(obj, "cfa"));
        d.tile = static_cast<uint16_t>(fieldInt(obj, "tile"));
        d.codec = static_cast<uint8_t>(std::max(1, fieldInt(obj, "codec")));
        d.frameCrc = fieldInt(obj, "frame_crc") != 0;
        d.pfor = fieldInt(obj, "pfor") == 1;
        if (d.codec == 6) {  // "steps": "level:step level:step ..."
            d.white = static_cast<uint16_t>(fieldInt(obj, "white"));
            std::regex_search(obj, m, std::regex(R"re("steps": "([^"]*)")re"));
            const std::string steps = m[1];
            const std::regex knot(R"((\d+):(\d+))");
            for (auto k = std::sregex_iterator(steps.begin(), steps.end(), knot); k != std::sregex_iterator(); ++k)
                d.steps[d.stepCount++] = {static_cast<uint16_t>(std::stoi((*k)[1])), static_cast<uint16_t>(std::stoi((*k)[2]))};
        }
        const auto rawBytes = slurp(dir / (name + ".raw"));
        std::vector<uint16_t> raw(rawBytes.size() / 2);
        for (size_t i = 0; i < raw.size(); ++i) raw[i] = rawBytes[2 * i] | (rawBytes[2 * i + 1] << 8);
        const auto expected = slurp(dir / (name + ".payload"));
        for (unsigned threads : {1u, 4u}) {
            std::vector<uint8_t> out;
            craw::encodeFrame(raw.data(), d.width, d, out, threads);
            // Exercise the recorder's direct-buffer path with padded input
            // stride and guards on both sides of the caller-owned output.
            std::vector<uint16_t> padded(size_t{d.width + 7} * d.height, 65535);
            for (uint32_t y = 0; y < d.height; ++y)
                std::copy_n(raw.data() + size_t{y} * d.width, d.width,
                            padded.data() + size_t{y} * (d.width + 7));
            std::vector<uint8_t> direct(expected.size() + 32, 0xA5);
            const size_t n = craw::encodeFrame(padded.data(), d.width + 7, d,
                                               direct.data() + 16, expected.size(), threads);
            bool ok = out == expected && n == expected.size() &&
                std::equal(expected.begin(), expected.end(), direct.begin() + 16) &&
                std::all_of(direct.begin(), direct.begin() + 16, [](uint8_t b) { return b == 0xA5; }) &&
                std::all_of(direct.end() - 16, direct.end(), [](uint8_t b) { return b == 0xA5; });
            try {
                craw::encodeFrame(raw.data(), d.width, d, direct.data() + 16, expected.size() - 1, threads);
                ok = false;
            } catch (const std::length_error&) {}
            ok &= std::all_of(direct.end() - 16, direct.end(), [](uint8_t b) { return b == 0xA5; });
            std::printf("%-6s %s threads=%u (%zu bytes)\n", ok ? "PASS" : "FAIL", name.c_str(),
                        threads, out.size());
            failures += !ok;
        }
        ++cases;
    }
    // kCodecs and kDeprecatedCodecs together list exactly the codecs the encoder accepts, once each.
    for (int id = 0; id < 256; ++id) {
        const auto has = [&](const craw::CodecInfo& c) { return c.id == id; };
        const auto count = std::count_if(std::begin(craw::kCodecs), std::end(craw::kCodecs), has) +
                           std::count_if(std::begin(craw::kDeprecatedCodecs), std::end(craw::kDeprecatedCodecs), has);
        if (count > 1) { std::printf("FAIL   codec id %d is listed twice\n", id); ++failures; }
        const bool listed = count != 0;
        const std::vector<uint16_t> raw(64 * 32, 512);
        std::vector<uint8_t> out;
        craw::FrameDesc d{64, 32, 10, craw::Cfa::RGGB, 16, 0};
        d.codec = static_cast<uint8_t>(id);
        bool accepted = true;
        try { craw::encodeFrame(raw.data(), 64, d, out); } catch (const std::invalid_argument&) { accepted = false; }
        if (accepted != listed) { std::printf("FAIL   kCodecs and encoder disagree on id %d\n", id); ++failures; }
    }
    // CRAW Auto: the smallest files that fit, else the fastest codec; never a lossy or unmeasured one.
    {
        const std::vector<craw::CodecSpeed> speeds = {{3, 1500}, {5, 700}, {6, 5000}};
        const auto is = [&](uint8_t want, double fps, const std::vector<craw::CodecSpeed>& s, double load) {
            const uint8_t got = craw::chooseCodec(s, 4000, 3000, fps, load);  // 12 MP
            if (got != want) { std::printf("FAIL   chooseCodec %g fps: %d, want %d\n", fps, got, want); ++failures; }
        };
        is(5, 30, speeds, 0.6);      // 360 of 420 MP/s
        is(5, 35, speeds, 0.6);      // exactly the limit
        is(3, 36, speeds, 0.6);
        is(3, 60, speeds, 0.6);
        is(3, 240, speeds, 0.6);     // nothing fits: the fastest
        is(5, 240, {{5, 700}}, 0.6);
        // Mid-range phone, 12.5 MP: Dense at 30 fps, Live at 60.
        for (const std::vector<craw::CodecSpeed>& s : {std::vector<craw::CodecSpeed>{{3, 1957}, {5, 868}}, {{3, 1521}, {5, 680}}}) {
            if (craw::chooseCodec(s, 4080, 3060, 30) != 5 || craw::chooseCodec(s, 4080, 3060, 60) != 3) {
                std::printf("FAIL   chooseCodec at 12.5 MP\n");
                ++failures;
            }
        }
        // Relative core speeds of real chip layouts -> cores for codec 5, low-end or not.
        const auto cores = [&](const char* what, const std::vector<long>& capacity, size_t fast, bool lowEnd, const char* soc = "") {
            const std::vector<unsigned> got = craw::fastCores(capacity);
            if (got.size() != fast || craw::lowEndPhone(got, soc) != lowEnd) {
                std::printf("FAIL   %s: %zu fast cores, want %zu; low-end %d\n", what, got.size(), fast, int(craw::lowEndPhone(got, soc)));
                ++failures;
            }
        };
        cores("4+4", {225, 225, 225, 225, 1024, 1024, 1024, 1024}, 4, false, "MT6878");
        cores("4+4 low-end chip", {225, 225, 225, 225, 1024, 1024, 1024, 1024}, 4, true, "S5E8835");
        cores("6+2", {250, 250, 250, 250, 250, 250, 1024, 1024}, 2, true);
        cores("6+1+1", {330, 330, 330, 330, 330, 330, 930, 1024}, 2, true);
        cores("4+3+1", {300, 300, 300, 300, 760, 760, 760, 1024}, 4, false);
        cores("4+2+2, slow middle", {160, 160, 160, 160, 498, 498, 1024, 1024}, 4, false);
        cores("6+2, no efficiency cores", {820, 820, 820, 820, 820, 820, 1024, 1024}, 8, false);
        cores("8 equal cores", std::vector<long>(8, 1024), 8, false);
        cores("unknown", {}, 0, false);
        cores("unreadable", {0, 0, 0, 0}, 0, false);
        is(3, 5, {{3, 1150}, {5, 450}}, 0.6);  // too slow a phone, even where 60 MP/s would fit
        is(craw::kDefaultCodec, 30, {}, 0.6);
        is(craw::kDefaultCodec, 30, {{3, 0}, {5, 0}}, 0.6);
        const auto measured = craw::measureCodecSpeeds(2, 20);
        bool ok = measured.size() == 2 && measured[0].id == 3 && measured[1].id == 5;
        for (const craw::CodecSpeed& s : measured) ok &= s.mpPerSecond > 0;
        if (!ok) { std::printf("FAIL   measureCodecSpeeds\n"); ++failures; }
    }
    // Range checks must also reject input on the new direct-buffer path.
    for (uint8_t codec : {uint8_t{1}, uint8_t{2}, uint8_t{5}, uint8_t{6}}) {
        std::vector<uint16_t> raw(64 * 32, 512);
        raw[64 * 17 + 9] = 1024;
        std::vector<uint8_t> dst(64 * 32 * 3);
        craw::FrameDesc d{64, 32, 10, craw::Cfa::RGGB, 16, 0};
        d.codec = codec;
        try {
            craw::encodeFrame(raw.data(), 64, d, dst.data(), dst.size());
            ++failures;
        } catch (const std::invalid_argument&) {}
    }
    // Codec 6: malformed step tables are refused; the noise estimate recovers a known model.
    {
        std::vector<uint16_t> raw(1536 * 1024);
        std::mt19937 rng(7);
        std::normal_distribution<double> n;
        craw::FrameDesc d{1536, 1024, 12, craw::Cfa::RGGB, 128, 0};
        d.codec = 6;
        for (size_t i = 0; i < raw.size(); ++i) {
            const double x = 3000.0 * double(i / 1536) / 1024;
            raw[i] = static_cast<uint16_t>(std::clamp(256 + x + n(rng) * std::sqrt(9 + 0.5 * x) + 0.5, 0.0, 4095.0));
        }
        craw::NoiseModel m;
        bool ok = craw::estimateNoise(raw.data(), 1536, d, 256, 4095, m) && std::abs(m.gain / 0.5 - 1) < 0.15;
        for (int bad = 0; bad < 3; ++bad) {
            craw::FrameDesc b = d;
            b.stepCount = 2;
            b.steps[0] = {100, 2};
            b.steps[1] = bad == 0 ? craw::StepKnot{100, 3} : bad == 1 ? craw::StepKnot{200, 0} : craw::StepKnot{4096, 3};
            std::vector<uint8_t> out;
            try {
                craw::encodeFrame(raw.data(), 1536, b, out);
                ok = false;
            } catch (const std::invalid_argument&) {}
        }
        std::printf("%-6s noise model (gain %.3f, read variance %.2f)\n", ok ? "PASS" : "FAIL", m.gain, m.readVar);
        failures += !ok;
    }
    // SPEC 2.1/2.2 metadata: JSON helpers, and hot pixels kept out of the noise estimate.
    {
        bool ok = craw::noiseModelJson({0.5, 9}, 256, "estimated") ==
                  R"({"read_var":9,"gain":0.5,"black":256,"source":"estimated"})";
        ok = ok && craw::noiseModelJson({-1, 9}, 256, "measured").empty();
        const uint32_t xy[] = {5, 2, 1, 0, 3, 2, 5, 2};
        ok = ok && craw::hotPixelsJson(xy, 4) == "[[1,0],[3,2],[5,2]]" && craw::hotPixelsJson(nullptr, 0) == "[]";
        ok = ok && craw::jsonWithMember("{}", "k", "1") == R"({"k":1})";
        ok = ok && craw::jsonWithMember(R"( {"a":2} )", "k", "[1]") == R"( {"a":2,"k":[1]} )";
        ok = ok && craw::jsonWithMember(R"({"k":0})", "k", "1") == R"({"k":0})";
        ok = ok && craw::jsonWithMember("{}", "k", "") == "{}" && craw::jsonWithMember("[]", "k", "1") == "[]";
        // A noisy ramp with listed hot pixels in many blocks: the estimate stays right.
        const uint32_t W = 1536, H = 1024;
        std::vector<uint16_t> raw(size_t{W} * H);
        std::mt19937 rng(9);
        std::normal_distribution<double> n;
        for (size_t i = 0; i < raw.size(); ++i) {
            const double x = 3000.0 * double(i / W) / H;
            raw[i] = static_cast<uint16_t>(std::clamp(256 + x + n(rng) * std::sqrt(9 + 0.5 * x) + 0.5, 0.0, 4095.0));
        }
        std::vector<uint32_t> hot;
        for (uint32_t y = 5; y < H; y += 96)
            for (uint32_t x = 7; x < W; x += 96) {
                raw[size_t{y} * W + x] = 3900;
                hot.insert(hot.end(), {x, y});
            }
        craw::FrameDesc d{W, H, 12, craw::Cfa::RGGB, 128, 0};
        craw::NoiseModel listed;
        ok = ok && craw::estimateNoise(raw.data(), W, d, 256, 4095, listed, hot.data(), hot.size() / 2) &&
             std::abs(listed.gain / 0.5 - 1) < 0.15;
        std::printf("%-6s noise/hot-pixel metadata (gain with hot pixels listed %.3f)\n", ok ? "PASS" : "FAIL", listed.gain);
        failures += !ok;
    }
    // SPEC 2.1 iso_table: evaluation with both rules (the proposal's vector) and its JSON.
    {
        using craw::IsoInterpolation;
        const craw::IsoNoiseEntry table[] = {{100, {1, 1}}, {200, {2, 4}}};  // {iso, {gain, readVar}}
        auto at = [&](double iso, IsoInterpolation how, double gain, double readVar) {
            craw::NoiseModel m{-1, -1};
            return craw::noiseAtIso(table, 2, iso, how, m) && std::abs(m.gain - gain) < 1e-12 &&
                   std::abs(m.readVar - readVar) < 1e-12;
        };
        bool ok = at(150, IsoInterpolation::ReadVarIso2, 1.5, 2.25) && at(150, IsoInterpolation::Linear, 1.5, 2.5);
        for (auto how : {IsoInterpolation::Linear, IsoInterpolation::ReadVarIso2})
            ok = ok && at(50, how, 1, 1) && at(100, how, 1, 1) && at(200, how, 2, 4) && at(400, how, 2, 4);
        const craw::IsoNoiseEntry unsorted[] = {{200, {1, 1}}, {200, {2, 4}}}, negative[] = {{100, {-1, 1}}};
        craw::NoiseModel m;
        ok = ok && !craw::noiseAtIso(table, 0, 100, IsoInterpolation::Linear, m) &&
             !craw::noiseAtIso(unsorted, 2, 100, IsoInterpolation::Linear, m) &&
             !craw::noiseAtIso(negative, 1, 100, IsoInterpolation::Linear, m) &&
             !craw::noiseAtIso(table, 2, std::nan(""), IsoInterpolation::Linear, m);
        ok = ok && craw::isoTableJson(table, 2, 64, "measured", IsoInterpolation::ReadVarIso2) ==
                       R"({"type":"iso_table","interpolation":"gain_iso_read_iso2","black":64,"source":"measured",)"
                       R"("entries":[{"iso":100,"read_var":1,"gain":1},{"iso":200,"read_var":4,"gain":2}]})";
        ok = ok && craw::isoTableJson(table, 1, 64, "measured", IsoInterpolation::Linear) ==
                       R"({"type":"iso_table","black":64,"source":"measured","entries":[{"iso":100,"read_var":1,"gain":1}]})";
        ok = ok && craw::isoTableJson(unsorted, 2, 64, "measured", IsoInterpolation::Linear).empty();
        std::printf("%-6s iso_table noise model (iso^2 read variance at ISO 150: 2.25)\n", ok ? "PASS" : "FAIL");
        failures += !ok;
    }
    // Writer smoke test.
    {
        std::vector<uint16_t> frame(64 * 32, 100);
        craw::FrameDesc d{64, 32, 10, craw::Cfa::RGGB, 16, 0};
        const auto path = fs::temp_directory_path() / "craw_writer_test.craw";
        craw::Writer w(path.string(), R"({"sensor":{"width":64,"height":32}})");
        const std::vector<uint8_t> jpeg{0xFF, 0xD8, 'a', 'p', 'p', 0xFF, 0xD9};  // stored as is
        w.addThumbnail(0, jpeg.data(), jpeg.size());
        bool refused = false;
        try { w.addThumbnail(0, reinterpret_cast<const uint8_t*>("nope"), 4); } catch (const std::invalid_argument&) { refused = true; }
        std::vector<uint8_t> rgb(35 * 21 * 3);  // odd size
        for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = uint8_t(i * 7 + i / 105);
        const auto picture = craw::encodeThumbnail(rgb.data(), 35, 21);
        w.addThumbnail(0, picture.data(), picture.size());
        try { craw::encodeThumbnail(rgb.data(), 0, 21); refused = false; } catch (const std::invalid_argument&) {}
        w.addFrame(frame.data(), 64, d, 0);
        craw::ImuSample s{0, 0.1f, 0.2f, 0.3f};
        w.addImu(craw::ImuSensor::Gyroscope, &s, 1);
        float gains[16] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
        w.addShading(0, 1, 2, 2, gains);
        w.close();
        const auto bytes = slurp(path);
        const bool ok = bytes.size() > 16 && std::string(bytes.end() - 8, bytes.end() - 1) == "CRAWEND" &&
                        refused && std::search(bytes.begin(), bytes.end(), jpeg.begin(), jpeg.end()) != bytes.end() &&
                        std::search(bytes.begin(), bytes.end(), picture.begin(), picture.end()) != bytes.end();
        std::printf("%-6s writer trailer\n", ok ? "PASS" : "FAIL");
        failures += !ok;
    }
    std::printf("%d vectors, %d failures\n", cases, failures);
    return failures || cases == 0;
}
