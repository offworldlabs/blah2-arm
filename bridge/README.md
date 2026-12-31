# retina-sdr-bridge

Docker Desktop on a Mac cannot pass USB devices to containers, so blah2 in
Docker cannot reach an RSPduo directly. `retina-sdr-bridge` runs natively on
the Mac, drives the RSPduo through SDRplay's macOS API using blah2's own
`RspDuo` code, and serves the IQ over the IQ stream protocol
([docs/iq-stream.md](../docs/iq-stream.md)). blah2 reads it with its
`Network` capture source (`BLAH2_CAPTURE_TYPE=Network`).

The same sources build `retina-sdr-bridge.exe` for Windows x64 (see
[Windows](#windows)). `macos/` and `windows/` are the CMake entries for each
platform; the targets are in `bridge.cmake`.

## Build

Needs the Xcode command line tools (`xcode-select --install`) and CMake 3.20
or later. In `macos/`:

```sh
./build.sh              # universal arm64 + x86_64 binary in build/retina-sdr-bridge
./build.sh --test       # same, then run the stream test
./build.sh ~/bridge-build  # another build directory
```

The binary runs on macOS 11 and later. SDRplay's API is not needed to build:
the bridge loads it at run time, and the API headers come from
`lib/sdrplay-3.15.2/inc`. rapidjson is fetched at configure time; to build
offline, point it at a checkout:
`./build.sh -- -DFETCHCONTENT_SOURCE_DIR_RAPIDJSON=<rapidjson checkout>`.

## SDRplay API

Install SDRplay's API for macOS from <https://www.sdrplay.com/api/> (you
accept SDRplay's licence there). The bridge is built against API 3.15. It
looks for `/usr/local/lib/libsdrplay_api.so.3` and
`/Library/LaunchDaemons/com.sdrplay.service.plist`, both put there by
SDRplay's installer. Without them it still runs and reports `api-missing`; an
API installed while it runs is picked up at the next client connection.
SDRplay builds its 3.15.1 library for macOS 13 and later on Apple silicon
(10.15 on Intel).

Signed with the hardened runtime, as notarization requires, the bridge needs
the `com.apple.security.cs.disable-library-validation` entitlement. SDRplay
signs its library with its own Team ID, and without the entitlement macOS
refuses to load it ("mapping process and mapped file (non-platform) have
different Team IDs"), so the bridge reports `api-error`. `build.sh` does not
sign: the binary keeps the linker's ad-hoc signature, without the hardened
runtime, and loads the library as it is. RETINA Node's release build
(retina-desktop) signs the bridge it bundles with this entitlement.

## Run

```sh
retina-sdr-bridge [--listen <host:port>] [--stop-on-stdin-eof]   # default 127.0.0.1:30120
retina-sdr-bridge --connect <address:port> [--stop-on-stdin-eof]
```

One client at a time. Keep it on loopback: blah2 runs with host networking and
connects to `127.0.0.1`.

With `--connect` the bridge connects to a blah2 that listens
(`BLAH2_CAPTURE_LISTEN=true`), and keeps trying until one does. Docker Desktop
on Windows needs that to keep up with the radio: see "Who connects" in
docs/iq-stream.md.

- stdout: one JSON status line per change and every 5 s while streaming. The
  fields are listed under "Status lines" in docs/iq-stream.md. States:
  `waiting`, `streaming`, `api-missing`, `api-error`, `no-device`,
  `device-error`, `stopped`.
- stderr: logs.
- SIGTERM or SIGINT stops the device, prints state `stopped` and exits 0.
  Exit 1: cannot listen, or `--connect` was not given a numeric address.
  Exit 2: bad arguments.
- `--stop-on-stdin-eof` (off by default) also stops it that way when stdin
  reaches end of file: a parent without a console keeps a pipe to stdin open
  and closes it to stop the bridge, which then also stops if the parent dies.
- Keep a few cores free. SDRplay's service has a low priority, and on a Mac with
  every core busy the radio loses samples. The status line counts them (`lost`)
  and `seq` jumps by them: see "Lost samples" in docs/iq-stream.md.
- A missing API, no RSPduo, bad settings or a device error never end the
  process: the state is reported, and the next HELLO tries again.

## Windows

Build with llvm-mingw (UCRT), CMake 3.20 or later and Ninja, on Windows or in
a Linux container, with llvm-mingw's `bin` on `PATH` (or
`-DLLVM_MINGW_ROOT=<folder>`). From the repository root (the toolchain path
must be absolute):

```sh
cmake -S bridge/windows -B build-bridge-win -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/llvm-mingw-x86_64.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build build-bridge-win
```

This gives `retina-sdr-bridge.exe` and the stream test `testBridgeStream.exe`.
The C++ runtime is linked statically: the exe needs only Windows' own DLLs
and the Universal C Runtime.

The bridge finds SDRplay's API where SDRplay API specification v3.15,
section 6 ("API File Location") puts it, and checks in this order:

1. Installed: `x64\sdrplay_api.dll` in the folder named by the `Install_Dir`
   value of `HKEY_LOCAL_MACHINE\SOFTWARE\SDRplay\Service\API` (64-bit
   registry view, then the 32-bit one), else
   `C:\Program Files\SDRplay\API\x64\sdrplay_api.dll`; and the Windows
   service `SDRPlayAPIService`. Either missing: `api-missing`, the detail
   naming every place looked at.
2. The service is running (asking needs no administrator rights), else
   `api-error` "SDRplay API service is not running (stopped)".
3. The library loads, by its absolute path only, and has every function,
   else `api-error`.

Stop it with Ctrl+C, Ctrl+Break, by closing its console, at logoff or
shutdown, or with `--stop-on-stdin-eof` and its stdin closed. Without a
console (`CREATE_NO_WINDOW`), give it pipes for stdin, stdout and stderr and
`--stop-on-stdin-eof`. Status lines end in `\n` as on macOS; whatever
SDRplay's library prints goes to stderr.

## How it works

- `SdrplayApi.cpp` defines the `sdrplay_api_*` functions that RspDuo calls
  and forwards them to SDRplay's library, opened with `dlopen`
  (`SdrplayLibraryPosix.cpp`) or `LoadLibraryExW`
  (`SdrplayLibraryWindows.cpp`). The binary does not link the library, so it
  starts without it, and nothing of SDRplay's is bundled.
- `RspDuoDevice.cpp` builds blah2's `RspDuo` (src/capture/rspduo) with the
  settings in each HELLO. `RspDuo::fatal_handler` turns RspDuo's exits into
  an error reported to the client, and `RspDuo::halt()` ends `process()`, so
  a reconnecting blah2 can open the device again.
- The bridge opens the radio with USB bulk transfers; blah2 on the Pi uses
  isochronous ones.

## Third-party code

- rapidjson (MIT, Tencent), headers only, fetched at configure time at commit
  `24b5e7a8b27f42fa16b96fc70aade9106cf7102f`, the one blah2's vcpkg uses.
  `IqData.cpp` needs it.
- SDRplay API headers, already in this repo under `lib/`. No SDRplay binary is
  in the repo or in the build output.

## Not proved without hardware

An RSPduo on macOS (Apple silicon, API 3.15.1) has streamed both tuners at 2 MHz,
been retuned, stopped and opened again. These have not been tried:

- A/B alignment on a signal both tuners receive. The driver gives both tuners
  the same sample numbers, but no antennas were connected.
- Overload reporting.
- Streams longer than 100 seconds.
- Recovery after an SDRplay error part way through set-up.
- On Windows, anything past the install checks: the bridge has not run with
  SDRplay's Windows API, its service or an RSPduo.
