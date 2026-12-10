// SPDX-License-Identifier: Apache-2.0
//
// Encoder throughput benchmark. Prints one JSON object for device_bench.sh.
//   craw_bench [--input frame.raw --width W --height H] [--bits 10] [--frames 30]
//              [--threads N] [--tile 128] [--codec 1|2|3|4|6]
//              [--workers N]   N frames in flight, one thread each (recorder model)
//              [--noise GAIN,READVAR --black 64 --white 1023 --quality 1]  codec 6
// Without --input a deterministic synthetic sensor-like frame is used.
#include <craw/Encoder.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef CRAW_PROFILE
namespace craw { extern std::atomic<int64_t> gProfNs[3]; }
#endif

int main(int argc, char** argv) {
    craw::FrameDesc d{4080, 3060, 10, craw::Cfa::RGGB, 128, 0};
    std::string input;
    int frames = 30;
    bool direct = false;
    unsigned workers = 0, white = 0;
    craw::NoiseModel noise;
    double black = 0, quality = 1;
    unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string k = argv[i], v = argv[i + 1];
        if (k == "--direct") direct = v != "0";
        else if (k == "--input") input = v;
        else if (k == "--width") d.width = std::stoul(v);
        else if (k == "--height") d.height = std::stoul(v);
        else if (k == "--bits") d.bitDepth = static_cast<uint8_t>(std::stoi(v));
        else if (k == "--frames") frames = std::stoi(v);
        else if (k == "--threads") threads = std::stoul(v);
        else if (k == "--tile") d.tile = static_cast<uint16_t>(std::stoi(v));
        else if (k == "--codec") d.codec = static_cast<uint8_t>(std::stoi(v));
        else if (k == "--frame-crc") d.frameCrc = v != "0";
        else if (k == "--workers") workers = std::stoul(v);
        else if (k == "--noise") { if (std::sscanf(v.c_str(), "%lf,%lf", &noise.gain, &noise.readVar) != 2) return 2; }
        else if (k == "--black") black = std::stod(v);
        else if (k == "--white") white = std::stoul(v);
        else if (k == "--quality") quality = std::stod(v);
        else if (k == "--pfor") d.pfor = v != "0";
        else { std::fprintf(stderr, "unknown option %s\n", k.c_str()); return 2; }
    }
    if (d.codec == 6) craw::setNoiseSteps(d, noise, black, static_cast<uint16_t>(white), quality);
    std::vector<uint16_t> raw(size_t{d.width} * d.height);
    if (!input.empty()) {
        std::ifstream f(input, std::ios::binary);
        f.read(reinterpret_cast<char*>(raw.data()), raw.size() * 2);
        if (!f) { std::fprintf(stderr, "short read %s\n", input.c_str()); return 2; }
    } else {
        std::mt19937 rng(1234);
        std::normal_distribution<float> noise(0.f, 4.f);
        const float maxv = float((1u << d.bitDepth) - 1);
        for (uint32_t y = 0; y < d.height; ++y)
            for (uint32_t x = 0; x < d.width; ++x) {
                float v = maxv * (0.25f + 0.2f * std::sin(x * 0.004f) * std::cos(y * 0.006f)) + noise(rng);
                raw[size_t{y} * d.width + x] = static_cast<uint16_t>(std::clamp(v, 0.f, maxv));
            }
    }
    std::vector<uint8_t> out;
    const size_t tiles = size_t{(d.width / 2 + d.tile - 1) / d.tile} *
                         ((d.height / 2 + d.tile - 1) / d.tile);
    if (direct) out.resize(raw.size() * 2 + 28 + 5 * tiles);
    size_t encodedBytes = 0;
    auto encode = [&] {
        if (direct) encodedBytes = craw::encodeFrame(raw.data(), d.width, d, out.data(), out.size(), threads);
        else { craw::encodeFrame(raw.data(), d.width, d, out, threads); encodedBytes = out.size(); }
    };
    if (workers) {
        std::vector<std::thread> pool;
        std::vector<size_t> bytes(workers);
        std::atomic<int> next{0};
        std::atomic<unsigned> ready{0};
        std::atomic<bool> go{false};
        for (unsigned w = 0; w < workers; ++w) pool.emplace_back([&, w] {
            std::vector<uint8_t> buf(raw.size() * 2 + 4096 + 5 * tiles);
            craw::encodeFrame(raw.data(), d.width, d, buf.data(), buf.size(), 1);  // warm-up
            ++ready;
            while (!go) std::this_thread::yield();
            while (next.fetch_add(1) < frames) bytes[w] = craw::encodeFrame(raw.data(), d.width, d, buf.data(), buf.size(), 1);
        });
        while (ready < workers) std::this_thread::yield();
        const auto t0 = std::chrono::steady_clock::now();
        go = true;
        for (auto& t : pool) t.join();
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const double mp = double(d.width) * d.height / 1e6;
        std::printf("{\"tool\":\"craw_bench\",\"width\":%u,\"height\":%u,\"bits\":%u,\"workers\":%u,\"codec\":%u,\"frames\":%d,"
                    "\"fps\":%.2f,\"mpix_per_s\":%.1f,\"bpp\":%.3f}\n", d.width, d.height, d.bitDepth, workers, d.codec, frames,
                    frames / s, frames * mp / s, 8.0 * *std::max_element(bytes.begin(), bytes.end()) / (mp * 1e6));
        return 0;
    }
    encode();  // warm-up
    std::vector<double> ms;
    for (int i = 0; i < frames; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        encode();
        ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
#ifdef CRAW_PROFILE
    std::fprintf(stderr, "profile ms/frame: extract %.2f  code %.2f\n",
                 craw::gProfNs[0] / 1e6 / (frames + 1), craw::gProfNs[1] / 1e6 / (frames + 1));
#endif
    std::sort(ms.begin(), ms.end());
    const double p50 = ms[ms.size() / 2], p99 = ms[std::min(ms.size() - 1, ms.size() * 99 / 100)];
    const double mpix = double(d.width) * d.height / 1e6;
    std::printf("{\"tool\":\"craw_bench\",\"width\":%u,\"height\":%u,\"bits\":%u,\"threads\":%u,"
                "\"direct\":%s,\"codec\":%u,\"frame_crc\":%s,\"frames\":%d,\"p50_ms\":%.3f,\"p99_ms\":%.3f,\"mpix_per_s\":%.1f,"
                "\"fps\":%.2f,\"bpp\":%.3f,\"ratio\":%.3f}\n",
                d.width, d.height, d.bitDepth, threads, direct ? "true" : "false", d.codec, d.frameCrc ? "true" : "false", frames, p50, p99, mpix / (p50 / 1e3),
                1e3 / p50, 8.0 * encodedBytes / (double(d.width) * d.height),
                double(d.bitDepth) * d.width * d.height / 8.0 / encodedBytes);
}
