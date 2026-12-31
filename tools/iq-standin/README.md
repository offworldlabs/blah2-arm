# retina-iq-standin

A synthetic radio for blah2. It serves the IQ stream protocol
(`docs/iq-stream.md`) like the RSPduo bridge does, but the IQ is a generated
passive radar scene, streamed in real time. With it, blah2's `Network` capture
source and everything after it run without an RSPduo.

## The scene

- Reference (A): complex Gaussian noise through a 63-tap low-pass filter, so it
  fills about ±0.35 fs. I and Q each have an RMS of 4096 (-18 dBFS).
- Surveillance (B): the reference as the direct path at `--direct-db`, the
  reference delayed by exactly `--delay-samples` samples and shifted by
  `--doppler-hz` at `--target-db`, and independent white noise at -40 dB.
  Levels are powers relative to the reference.

The Doppler phase is continuous over the whole stream. Each connection
restarts the scene from `--seed`, so the same seed and fs give the same
samples. At the defaults nothing clips: full scale is 8 sigma on the reference.

## Build

macOS (Apple clang) or Linux (GCC 12 or later), CMake 3.25 or later. From the
repo root:

```sh
cmake -S tools/iq-standin -B tools/iq-standin/build
cmake --build tools/iq-standin/build -j
```

Configuring fetches rapidjson (third party, MIT licence) from GitHub at
commit `24b5e7a8b27f42fa16b96fc70aade9106cf7102f`, the one blah2's vcpkg build
pins. Only its headers are used. To build offline, point CMake at a copy of
that commit:

```sh
cmake -S tools/iq-standin -B tools/iq-standin/build \
  -DFETCHCONTENT_SOURCE_DIR_RAPIDJSON=/path/to/rapidjson
```

For Windows 10/11 x64, cross-build with llvm-mingw (statically linked, so the
exe needs no runtime DLLs) from the repo root:

```sh
cmake -S tools/iq-standin -B tools/iq-standin/build-win -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/llvm-mingw-x86_64.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build tools/iq-standin/build-win
```

## Usage

```sh
tools/iq-standin/build/retina-iq-standin --listen 127.0.0.1:30120
```

| Flag | Default | Meaning |
| --- | --- | --- |
| `--listen HOST:PORT` | `127.0.0.1:30120` | Address to listen on |
| `--connect ADDR:PORT` | | Connect to a blah2 that listens there (`BLAH2_CAPTURE_LISTEN=true`) instead of listening; a numeric address |
| `--delay-samples N` | 60 | Target delay behind the direct path, samples, 0 to 1000000 |
| `--doppler-hz HZ` | 120 | Target Doppler shift, Hz; a HELLO whose fs/2 is not above it gets `bad-settings` |
| `--target-db DB` | -70 | Target level, dB relative to the reference, -200 to 0 |
| `--direct-db DB` | -10 | Direct path level, dB relative to the reference, -200 to 0 |
| `--seed N` | 1 | Noise seed |
| `--repeat-second` | off | Work out one second of the scene and repeat it. Generating the scene live takes most of a slow CPU core, which a real radio would leave to blah2. `--doppler-hz` must be a whole number |
| `--stop-on-stdin-eof` | off | Stop like SIGTERM when stdin reaches end of file; needs a stdin the parent keeps open |
| `--help` | | Print the usage |

The client's HELLO sets fs (up to 20 MHz) and fc. A TUNE is always applied:
later frames carry its fc; gains and LNA state are ignored.

stdout carries only the JSON status lines (`"source":"synthetic"`), one per
state change and every 5 s while streaming; logs go to stderr. See "Status
lines" in `docs/iq-stream.md`. SIGTERM or SIGINT prints state `stopped` and
exits 0. Exit 1 means it could not listen (or `--connect` has no numeric
address), 2 bad arguments.

To feed blah2, run it with `BLAH2_CAPTURE_TYPE=Network` and
`BLAH2_CAPTURE_HOST` / `BLAH2_CAPTURE_PORT` pointing at the stand-in.

## What blah2 shows

With blah2's default config (fs 2 MHz, fc 503 MHz, CPI 0.5 s, clutter
filter on) and the stand-in's defaults, the map peaks at delay bin 60, that
is 60 × c / fs ≈ 8.99 km of bistatic range, and Doppler +120 Hz (bin +60 of
2 Hz), about 19 dB above the strongest noise cell. It is the strongest
detection by far: blah2 gives it an SNR of about 16 dB, while the noise's
false alarms stay under 8 dB. The direct path, at delay 0 and Doppler 0, is
removed by the clutter filter; without it, the direct path's sidelobes bury
the target.
