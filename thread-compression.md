# Thread Compression: HID / AirPlay / AXTP Runtime Integration

Date: 2026-06-22

Branch: `codex/hid-uxplay-cast`

Latest pushed commit at the time of writing: `cf96b1f Update AXTP C++ runtime to v0.8.9`

This document compresses the working context from the Codex thread that produced this branch. It is intended for the next engineer or agent picking up this branch.

## Product Direction

The target product shape is a single Windows receiver app, `nearcast`, that can receive:

- USB UVC/UAC streams.
- HID/AXTP audio-video streams.
- AirPlay streams through the forked UxPlay stack.

The architectural direction discussed in the thread is:

```text
source-specific transport handling
    USB / HID / AirPlay each handle their own transport details
        |
        v
shared media/session core where possible
    timestamp mapping, queueing, drop policy, stats, control state
        |
        v
Windows app UI and render/control surface
```

A key design decision was to separate transport flow control from playback flow control:

- USB/UVC mostly needs continuous draining and local dropping because upstream control is weak.
- HID/AXTP needs AXTP session, framed binary parsing, stream IDs, RPC/control, report polling, sequence handling, and keyframe recovery.
- AirPlay needs RAOP/DNSSD/FairPlay/GStreamer/UxPlay-specific protocol handling.
- After source-specific handling, video/audio should converge into common queueing, timing, stats, and renderer control where feasible.

Important nuance: this branch does not fully reach the final unified target yet. HID is the most integrated path through `MediaCore`. USB still uses the legacy Source Reader/D3D11 player path. AirPlay is wired as an opt-in embedded UxPlay runtime and still uses UxPlay/GStreamer rendering in the first slice.

## Current Branch State

The branch is pushed to:

```text
origin/codex/hid-uxplay-cast
```

Recent branch commits from `main`:

```text
da86d75 Add HID AXTP media path and rename app
c150730 feat: complete HID AXTP phase 1 diagnostics
cf3459f feat: stage UxPlay AirPlay integration scaffold
f534c28 build: add UxPlay MSVC build skeleton
43b75eb build: use UxPlay as submodule
7fba54a feat: simplify HID device selection
35f6671 feat: wire embedded UxPlay runtime
18f56f5 feat: improve AirPlay runtime diagnostics
9dceacb docs: prioritize Windows validation paths
d353dc6 Adapt AXTP runtime v0.8 layout
cf96b1f Update AXTP C++ runtime to v0.8.9
```

Current submodules:

```text
third_party/axtp-cpp-runtime: d1276a1, tag v0.8.9.0
third_party/uxplay: d79d755
```

`axtp-cpp-runtime` nested submodules are initialized and expected at:

```text
IXWebSocket: 2efe037
asio: 7609450
hidapi: c3509c1
json: d8ebaf6
websocketpp: 56123c8
```

Always run this after checkout:

```bat
git submodule update --init --recursive
```

## What Changed

### App Identity And Build

- The app is now `nearcast`.
- The build remains Windows-only.
- Main CMake now pulls in `third_party/axtp-cpp-runtime` through the runtime root CMake entry, not the old `sdk` or `tools/axtp-mediahost` subdirectories.
- The current AXTP runtime layout uses include prefixes such as:
  - `core/protocol/...`
  - `core/runtime/...`
  - `core/support/...`
- `axtpctl` commands in docs were updated for runtime v0.8 single CLI style:

```bat
build\Release\axtpctl.exe -t hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 list-hid
build\Release\axtpctl.exe -t hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 handshake
```

### HID / AXTP Path

The HID path is the most complete new path on this branch.

Main files:

- `src/hid/HidAxtpRuntimeHost.cpp`
- `src/hid/HidAxtpRuntimeHost.h`
- `src/hid/HidAxtpControlBridge.cpp`
- `src/hid/HidAxtpControlBridge.h`
- `src/media/MediaCore.cpp`
- `src/media/MediaCore.h`
- `tests/hid_axtp_protocol_test.cpp`
- `tests/hid_axtp_websocket_control_test.cpp`

Runtime behavior:

- Opens the AXTP HID runtime transport through `axtp-cpp-runtime`.
- Supports HID selection through VID/PID, usage page, usage, serial, path, report sizes, and debug shortcut.
- Opens AXTP session and sends `video.openStream` and `audio.openStream`.
- Routes H.264/AAC stream chunks into product-side `MediaCore`.
- Registers WebSocket JSON-RPC control methods for generated AXTP methods.
- Adds stream/render stats and rate-limited HID report diagnostics.
- Adds best-effort local stream close during shutdown.
- Supports keyframe recovery via `--hid-auto-keyframe-on-drop`.

Useful run commands:

```bat
build\Release\nearcast.exe --hid-debug
build\Release\nearcast.exe --source hid --vid 0x0581 --pid 0x2581 --usage-page 0x81
build\Release\nearcast.exe --source hid --hid-path "\\?\hid#..." --hid-ws-port 7010
build\Release\nearcast.exe --hid-debug --hid-auto-keyframe-on-drop
```

`--hid-debug` currently maps to the lab receiver target:

```text
--source hid --vid 0x0581 --pid 0x2581 --usage-page 0x81
```

### MediaCore

`MediaCore` is the product-side media queue/control layer used by the HID path.

It currently handles:

- Bounded video queue.
- Cursor-to-local-time mapping with initial buffer.
- Late video frame dropping.
- Queue-depth and byte-depth stats.
- Last audio/video cursor and age stats.
- A/V cursor delta reporting.
- Stream open/close forwarding into the media render host.

This is the beginning of the shared playback-flow-control layer discussed in the thread. It is not yet used by the legacy USB Source Reader path.

### USB Path

The existing Windows-native USB path remains:

```text
UVC H.264 -> Media Foundation Source Reader -> DXVA -> NV12 D3D11 texture -> D3D11 VideoProcessor -> DXGI swap chain
UAC PCM -> WASAPI capture -> WASAPI render
```

This path is still the practical default for USB devices. It has not been fully refactored into `MediaCore` yet.

Important existing traits:

- Uses Media Foundation Source Reader and D3D11/DXGI.
- Requests DXVA-backed NV12 surfaces.
- Fails visibly if the decoder returns system-memory samples where the zero-copy D3D11 path is expected.
- Has optional Capture Engine preview backend for diagnostics.
- Has `--video-backend self-test` for window/presentation diagnostics.
- Audio muting drains capture and writes silence instead of reopening devices.

### AirPlay / UxPlay Path

AirPlay integration is intentionally separated from the default build.

Main files:

- `src/airplay/AirPlayReceiverHost.cpp`
- `src/airplay/AirPlayReceiverHost.h`
- `src/airplay/AirPlayOptions.h`
- `cmake/NearcastUxPlay.cmake`
- `docs/UXPLAY_INTEGRATION.md`
- `third_party/uxplay`

Current behavior:

- Default build: AirPlay mode remains disabled/scaffolded and returns unsupported.
- Opt-in build with `-DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON`: builds and wires an embedded UxPlay runtime slice.
- UxPlay logs are bridged into the normal nearcast log.
- UxPlay keeps its GStreamer renderer path for now, defaulting to `d3d11videosink`.
- AirPlay uses UxPlay's own GStreamer window in this first slice, not the nearcast D3D11 child video window.

Opt-in build command:

```bat
cmake -S . -B build-airplay -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON
cmake --build build-airplay --config Release --parallel
```

AirPlay dependencies:

- GStreamer official MSVC x86_64 SDK.
- OpenSSL.
- libplist.
- Bonjour SDK.
- Forked UxPlay submodule.

The earlier architectural discussion said AirPlay should eventually become another source feeding the unified core/renderer. This branch does not complete that final migration. It first makes UxPlay embeddable and diagnosable from `nearcast`.

## Architecture Comparison From The Thread

The thread compared UxPlay/GStreamer and nearcast Win32 rendering.

UxPlay/GStreamer strengths:

- Protocol-aware AirPlay stack.
- RAOP/DNSSD/FairPlay/session behavior.
- GStreamer pipeline for parser/decoder/sink flexibility.
- Built-in clocking/buffering concepts.
- Cross-platform renderer choices.

UxPlay/GStreamer costs:

- Heavy Windows packaging.
- GStreamer plugin/runtime complexity.
- More opaque latency and pipeline state.
- First integration slice keeps a separate GStreamer window.

nearcast Win32 Source Reader/D3D11 strengths:

- Low dependency Windows-native path.
- DXVA decode to D3D11 texture.
- D3D11 VideoProcessor and DXGI swap chain.
- Easier control over presentation and diagnostics.

nearcast Win32 current limits:

- Windows-only.
- Primarily UVC/HID focused today.
- USB path still has its own playback loop rather than a fully shared `MediaCore` loop.

Final intended architecture:

```text
USB Source Adapter       HID/AXTP Source Adapter       AirPlay/UxPlay Source Adapter
        |                         |                              |
        +-------------------------+------------------------------+
                                  |
                            MediaCore
             clock mapping, queueing, drop policy, stats
                                  |
                         D3D11/WASAPI renderer
```

Current actual architecture:

```text
USB -> legacy SourceReaderD3D11Player / WasapiPcmRelay
HID -> AXTP runtime -> MediaCore -> AXTP mediahost render components
AirPlay -> opt-in embedded UxPlay -> GStreamer renderer/window
```

This distinction matters when planning the next step.

## Validation Already Performed

On macOS, full nearcast configure is expected to fail because the project has a Windows-only CMake guard.

Checks that were run successfully during this thread:

```sh
git diff --check

clang++ -std=c++17 -fsyntax-only tests/hid_axtp_protocol_test.cpp \
  -Isrc \
  -Ithird_party/axtp-cpp-runtime/include \
  -Ithird_party/axtp-cpp-runtime/tools/axtp-mediahost/src \
  -Ithird_party/axtp-cpp-runtime/third_party/json/include

clang++ -std=c++17 -fsyntax-only \
  tests/hid_axtp_websocket_control_test.cpp \
  src/hid/HidAxtpControlBridge.cpp \
  -Isrc \
  -Ithird_party/axtp-cpp-runtime/include \
  -Ithird_party/axtp-cpp-runtime/tools/axtp-mediahost/src \
  -Ithird_party/axtp-cpp-runtime/third_party/json/include

cmake -S third_party/axtp-cpp-runtime -B /private/tmp/axtp-runtime-v089-check \
  -DAXTP_CPP_RUNTIME_BUILD_SDK=ON \
  -DAXTP_CPP_RUNTIME_BUILD_TOOLS=ON \
  -DAXTP_CPP_RUNTIME_BUILD_MEDIAHOST=OFF \
  -DAXTP_CPP_RUNTIME_BUILD_TESTS=OFF \
  -DAXTP_CPP_RUNTIME_BUILD_CONFORMANCE=OFF \
  -DAXTP_CPP_RUNTIME_ENABLE_INSTALL=OFF \
  -DAXTP_BUILD_JSON_RPC=ON \
  -DAXTP_BUILD_OPTIONAL_TRANSPORTS=ON

cmake --build /private/tmp/axtp-runtime-v089-check --target axtpctl --config Release -j 4
```

The `axtpctl` build passed. Warnings observed were from vendored `hidapi` and `IXWebSocket`, not from nearcast code.

Windows validation still needed:

```bat
git submodule update --init --recursive
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
build\Release\axtpctl.exe -t hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 list-hid
build\Release\axtpctl.exe -t hid --vid 0x0581 --pid 0x2581 --usage-page 0x81 handshake
build\Release\nearcast.exe --hid-debug
```

AirPlay validation still needed on Windows with third-party dependencies installed:

```bat
cmake -S . -B build-airplay -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=ON
cmake --build build-airplay --config Release --parallel
build\Release\nearcast.exe --source airplay --airplay-name nearcast --airplay-debug
```

## Known Gaps And Next Work

High priority:

- Run full Windows/MSVC build and tests on this branch.
- Test actual HID device enumeration, handshake, stream open, video, audio, and shutdown.
- Confirm `axtp-cpp-runtime` v0.8.9 generated method IDs and schemas match the sender firmware/app.
- Validate `--hid-auto-keyframe-on-drop` against real packet loss or late/drop bursts.
- Confirm WebSocket JSON-RPC control surface only exposes the intended generated methods.

Medium priority:

- Move more of the USB playback timing/queue/drop stats into `MediaCore`, or explicitly keep USB separate with a documented reason.
- Decide whether AirPlay should feed decoded D3D11 textures into nearcast's renderer or remain a UxPlay/GStreamer renderer path for the next milestone.
- Package AirPlay dependencies for release builds if `NEARCAST_ENABLE_AIRPLAY_UXPLAY=ON` becomes product-facing.
- Reconcile `docs/UXPLAY_INTEGRATION.md` with the newer embedded-runtime work; parts of that doc describe an older scaffold-only state.

Longer-term target:

- Make `source` replaceable, `media core` shared, `renderer/control state` unified.
- Preserve source-specific transport control:
  - HID/AXTP report/session/RPC handling stays in HID adapter.
  - AirPlay RAOP/DNSSD/FairPlay/GStreamer or decoder bridge stays in AirPlay adapter.
  - USB UVC/UAC capture quirks stay in USB adapter.
- Keep cross-source playback behavior consistent:
  - bounded queues,
  - late drop,
  - keyframe recovery where supported,
  - timestamp/cursor mapping,
  - audio/video stats,
  - diagnostic logging.

## Files To Read First

For HID:

- `src/hid/HidAxtpRuntimeHost.cpp`
- `src/hid/HidAxtpControlBridge.cpp`
- `src/media/MediaCore.cpp`
- `tests/hid_axtp_protocol_test.cpp`
- `tests/hid_axtp_websocket_control_test.cpp`

For AirPlay:

- `src/airplay/AirPlayReceiverHost.cpp`
- `cmake/NearcastUxPlay.cmake`
- `docs/UXPLAY_INTEGRATION.md`
- `third_party/uxplay/renderers/video_renderer.c`
- `third_party/uxplay/lib/raop_rtp_mirror.c`

For USB:

- `src/video/SourceReaderD3D11Player.cpp`
- `src/audio/WasapiPcmRelay.cpp`
- `src/device/UvcDeviceEnumerator.cpp`
- `src/device/UacDeviceEnumerator.cpp`

For app mode/CLI:

- `src/main.cpp`
- `src/App.cpp`
- `README.md`
- `ROADMAP.MD`

## Practical Handoff Notes

- Do not edit files inside `third_party/axtp-cpp-runtime` or `third_party/uxplay` from this repo unless intentionally updating submodule pointers.
- If UxPlay changes are needed, commit them in the forked UxPlay repository first, then update this repo's `third_party/uxplay` pointer.
- If AXTP runtime changes are needed, update the runtime repository first, then update this repo's `third_party/axtp-cpp-runtime` pointer.
- Keep `git submodule status --recursive` clean before committing.
- This branch has already been pushed after the AXTP runtime v0.8.9 update. This document is the only new uncommitted file after it is created.
