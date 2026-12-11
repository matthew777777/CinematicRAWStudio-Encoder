# CRAW frame codecs: what changes and what stays the same

This guide explains the six frame-codec IDs used inside a `.craw` recording. It is intended for camera developers and users comparing recording and archive options. The exact bitstream rules are in the [format specification](https://github.com/matthew777777/CinematicRAWStudio-Spec/blob/main/SPEC.md); this page explains the practical differences.

## The short version

CRAW stores camera samples before demosaicing. A Bayer sensor records a mosaic: each photosite measures one colour, and a later RAW developer reconstructs a full-colour image. The lossless codecs preserve those original sample values exactly. They do not apply white balance, a creative look or demosaicing.

| ID | Name | Fidelity | Current status / typical role |
|---:|---|---|---|
| 1 | Balanced — Legacy (historical name Fast) | Lossless | Deprecated; read old recordings, do not choose for new captures. |
| 2 | Live v1 — Legacy | Lossless | Deprecated; read old recordings, do not choose for new captures. |
| 3 | Live | Lossless | Current live-recording codec. |
| 4 | Compact — Legacy | Lossless | Deprecated; retained for compatibility with existing files. |
| 5 | Dense | Lossless | Current compact archive option; more encoding work than Live. |
| 6 | Live VL | **Lossy** | Optional smaller live recording when a measured noise model is available. |

Codec IDs are permanent format identifiers. A menu label or the position of an option is not a substitute for the numeric ID. Legacy names remain in older reports and metadata; they do not identify a different codec from the corresponding ID above.

## What compression does

Nearby sensor samples are often related. An encoder can predict a value from neighbouring samples and store the difference instead of the full value.

```text
Actual sample:       2037
Predicted sample:    2034
Stored difference:      +3

Decoder: 2034 + 3 = 2037
```

For a lossless codec, the decoder reconstructs the exact original integer. A poor prediction does not change image quality; it only makes the difference harder to compress.

CRAW codecs use different prediction and entropy-coding strategies. The tradeoff is between encoded size, CPU time, memory use and how well the method handles noise and unusual detail.

## Codec behaviour

### ID 1 — Balanced (legacy)

Uses colour-plane relationships, a MED edge-aware predictor and causal block-adaptive Rice coding. It remains readable for older recordings but is deprecated: current measurements do not show a compelling advantage over Live.

### ID 2 — Live v1 (legacy)

Uses left-neighbour prediction and adaptive fixed-width blocks. This was an earlier recording-oriented design. It remains readable, but has been superseded by codec 3.

### ID 3 — Live

Uses four-neighbour prediction and adaptive fixed-width block packing, with optional patched-block handling. It is the current lossless live-recording choice. The default live encoder and the cited comparison runs have patched-block search disabled; do not assume every optional path is enabled in a given build.

### ID 4 — Compact (legacy)

Searches several predictors per tile and records block Rice parameters. It was designed for offline recompression, but its measured encode/decode cost was high relative to Live. It is deprecated and retained so existing files remain readable.

### ID 5 — Dense

Fits a predictor per tile using information across colour planes, then codes residuals with contextual Rice coding in four bit streams. It is the current lossless archive option. On tested material it can produce smaller files than Live, at a higher encoding cost. Results depend on scene content; read the dated [Dense report](https://github.com/matthew777777/CinematicRAWStudio-Spec/blob/main/results/dense-20261210/README.md) before treating a size claim as general.

### ID 6 — Live VL (lossy)

Uses a measured sensor-noise model to round samples at a step below the estimated noise, then predicts and codes the retained values. The decoded samples are the rounded values—not the original sensor values. This is a lossy mode even when the visual difference is difficult to see.

Do not describe codec 6 as lossless. Its "visually lossless" label is a design intention, not a result of a broad controlled viewer study. If the camera cannot provide a trustworthy noise estimate, the safe behaviour is to leave that frame lossless.

## Noise, scene content and file size

Lossless compression preserves noise as well as image detail. Random noise is difficult to predict, so high-noise frames commonly need more bits. A codec that wins on a clean daylight frame may lose on a high-ISO frame.

Codec 6 can save more space when the measured noise is larger, but it does so by discarding small sample differences. That is a different tradeoff from lossless prediction. Keep codec 6 results separate from lossless size comparisons.

## CRAW container versus CinemaDNG

These names describe different layers:

- **CRAW** is the recording container. It can hold frames, audio, metadata, timestamps, motion samples, lens-shading data and previews.
- **A frame codec** (ID 1–6) describes how the frame samples are encoded inside that container.
- **CinemaDNG** is an export representation: a sequence of DNG files, with audio exported separately by the desktop tools.

Exporting CinemaDNG does not mean the original CRAW container is itself a DNG file. For format-level details, consult the [Spec repository](https://github.com/matthew777777/CinematicRAWStudio-Spec).

## Choosing a mode

- For new lossless capture, use **Live (3)** unless a measured workflow justifies another option.
- For offline lossless archiving, evaluate **Dense (5)** against the actual footage and available CPU budget.
- Use **Live VL (6)** only when lossy capture is acceptable and the noise model is valid for the sensor and capture mode.
- Keep old files readable; do not rewrite legacy codec IDs or reinterpret their payloads.

For measured size, speed and test limitations, see the [codec benchmark index](https://github.com/matthew777777/CinematicRAWStudio-Spec/blob/main/BENCHMARKS.md).
