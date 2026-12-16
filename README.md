# Cinematic RAW Studio — Encoder

**Put RAW video recording in your app.**

The Encoder is everything a recorder needs to write `.craw`: one open file that holds sensor frames, capture metadata, audio, motion (IMU) samples and lens data side by side. It's a compact C++20 library with a streaming container writer, so frames go to disk as they arrive, plus frame codecs from lossless archive to live capture and two ready-to-use command-line programs.

- **Stream-safe by design.** The container is written incrementally, so a take stays recoverable even if recording stops unexpectedly.
- **One file, the whole shot.** Picture, sound, motion and calibration stay together, never scattered across sidecar files.
- **Codecs for every stage.** Live recording codecs for capture, and lossless CRAW Dense for archiving.
- **Proven compatible.** Output is checked against the shared golden vectors in the [Spec repository](https://github.com/matthew777777/CinematicRAWStudio-Spec/blob/main/SPEC.md), so every Decoder, app and tool reads it the same way.

Only need to open or convert existing recordings? Use the [Decoder](https://github.com/matthew777777/CinematicRAWStudio-Decoder).

## Build

Requirements: CMake 3.20 or newer, a C++20 compiler and a threads implementation. Ninja is optional but used in these examples.

Clone the Encoder and Spec repositories next to each other:

```
workspace/
  CinematicRAWStudio-Encoder/
  CinematicRAWStudio-Spec/
```

Then build:

```sh
cmake -S CinematicRAWStudio-Encoder -B build -G Ninja
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

If the Spec checkout is elsewhere, set `CRAW_SPEC_DIR`:

```sh
cmake -S . -B build -DCRAW_SPEC_DIR=/path/to/CinematicRAWStudio-Spec
```

The build produces the `CrawEncoder` library and, by default, `craw_enc`, `craw_bench` and the conformance tests. To omit command-line tools or tests, set `CRAW_BUILD_TOOLS=OFF` or `CRAW_BUILD_TESTS=OFF`.

For an Android arm64 build, use `scripts/build_android.sh` with the Android NDK installed and configured.

## Write a recording from C++

The public headers are under `include/craw/`. The writer accepts a JSON string for the file's static metadata and appends frame and ancillary data as the recording arrives.

```cpp
#include <craw/Writer.h>

craw::Writer writer("take.craw", metaJson);

craw::FrameDesc frame;
frame.width = 4080;
frame.height = 3060;
frame.bitDepth = 12;
frame.cfa = craw::Cfa::RGGB;

writer.addFrame(raw16, strideSamples, frame, timestampNs, frameJson);
writer.addAudio(audioTimestampNs, craw::AudioFormat::F32,
                2, 48000, interleavedSamples, audioFrameCount);
writer.addImu(craw::ImuSensor::Gyroscope, gyroSamples, gyroSampleCount);
writer.close();
```

This is the shape of the API; use the declarations in `include/craw/Writer.h` for the exact types and overloads in the checkout you are building. The frame buffer contains unsigned 16-bit samples. `strideSamples` is measured in samples, not bytes. Timestamps are nanoseconds in the recording's declared clock domain.

A lens-shading map can be written with `addShading`; frames refer to the relevant map through their frame metadata. A preview image can be stored with `addThumbnail`. The format and preview encoding rules are described in [SPEC.md](https://github.com/matthew777777/CinematicRAWStudio-Spec/blob/main/SPEC.md).

## Encode frames in parallel

For a live recorder, frame compression can run on worker threads while one writer thread commits completed payloads in capture order:

```cpp
size_t bytes = craw::encodeFrame(raw16, strideSamples, frameDesc,
                                 destination, destinationCapacity);
writer.addEncodedFrame(destination, bytes, timestampNs, frameJson);
```

The caller-buffer overload lets the recorder control allocation and bound per-worker memory. Do not write completed frames to the container in completion order: preserve the intended frame sequence and timestamps.

Samples outside the range declared by `bitDepth` are rejected. The encoder does not silently clamp or rescale them.

## Choose a codec

| ID | Name | Use |
|---:|---|---|
| 3 | CRAW Live | Default fast lossless recording choice. |
| 5 | CRAW Dense | Second recording choice; more computation for compact output. |
| 6 | CRAW Live VL | Optional lossy mode; requires a noise model. |
| 1, 2, 4 | Legacy codecs | Kept for compatibility and testing, not recommended for new recordings. |

The IDs are part of the file format. Store the numeric ID in preferences and recordings; do not store the display label or its position in a menu. The library exposes codec names and metadata in `<craw/CodecNames.h>`.

Codec 6 is not lossless. It rounds sample values according to a noise estimate before encoding. A decoder reproduces the rounded values exactly, not the original sensor values. If a trustworthy noise model is unavailable, do not assume one from a generic platform profile; the library supports leaving the frame lossless.

Record the model behind each codec 6 step table in that frame's JSON as `"noise_model"` (`craw::noiseModelJson`, `craw::jsonWithMember`); `craw_enc` does this itself. Known hot pixels go in the META JSON as `"sensor": {"hot_pixels": [[x, y], ...]}` (`craw::hotPixelsJson`). Samples are stored unchanged, and `craw::estimateNoise` can skip the listed pixels. Both fields are defined in SPEC.md sections 2.1 and 2.2.

A model measured at several ISOs is a SPEC 2.1 `iso_table` (`craw::IsoNoiseEntry`): `craw::noiseAtIso` evaluates it at a frame's ISO the way readers do, and `craw::isoTableJson` writes it for META `sensor.noise_model`. With `craw::IsoInterpolation::ReadVarIso2` (`"interpolation": "gain_iso_read_iso2"`) read variance is interpolated in ISO², as sensor read noise behaves, instead of linearly; readers without it fall back to linear. `craw_enc --noise-table FILE [--noise-interp iso2]` does both for codec 6, using each frame's `iso`.

The complete codec definitions and compatibility rules are in [SPEC.md](https://github.com/matthew777777/CinematicRAWStudio-Spec/blob/main/SPEC.md). Performance comparisons and their limitations are in [BENCHMARKS.md](https://github.com/matthew777777/CinematicRAWStudio-Spec/blob/main/BENCHMARKS.md).

## Command-line tools

### `craw_enc`

Create a CRAW file from raw frame files:

```sh
craw_enc take.craw --width 4080 --height 3060 --bits 12 \
  --cfa RGGB --fps 30 frame000.raw frame001.raw frame002.raw
```

Input frames are unsigned 16-bit little-endian samples. Run `craw_enc --help` for the complete options supported by the built version, including metadata, previews and per-frame sidecars.

### `craw_bench`

Measure encoder throughput and output size:

```sh
craw_bench --bits 12
```

For repeatable comparisons, record the exact input, codec, thread count, build type, device and thermal state. A microbenchmark is not a measurement of a complete camera pipeline or sustained recording.

## Tests

```sh
ctest --test-dir build --output-on-failure
```

The conformance test compares encoded output against the Spec repository's golden vectors. Keep the Spec checkout available at the path configured by `CRAW_SPEC_DIR`.

## License

Apache-2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
