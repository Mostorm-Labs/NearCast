# Third-Party Notices

This project now contains two dependency profiles:

- The UVC/UAC and HID/AXTP receiver paths remain Windows-native and low-overhead.
- The planned AirPlay mode stages UxPlay source and will require GPLv3-compatible distribution plus additional multimedia and networking dependencies.

## UxPlay / RPiPlay

- Location: `third_party/uxplay`
- License: GPLv3
- Purpose: AirPlay, RAOP, FairPlay, DNSSD, mirroring, audio, and GStreamer renderer implementation planned for `--source airplay`.
- Status: source staged, not yet linked into the `nearcast` executable.

## playfair

- Location: `third_party/uxplay/lib/playfair`
- License: see `third_party/uxplay/lib/playfair/LICENSE.md`
- Purpose: FairPlay-related compatibility code used by UxPlay.

## llhttp

- Location: `third_party/uxplay/lib/llhttp`
- License: MIT, see `third_party/uxplay/lib/llhttp/LICENSE-MIT`
- Purpose: HTTP parsing used by UxPlay.

## mongoose

- Location: `third_party/uxplay/third_party/mongoose`
- License: MIT, see `third_party/uxplay/third_party/mongoose/LICENSE`
- Purpose: embedded HTTP/WebSocket support used by UxPlay-side code.

## GStreamer

- Expected source: official GStreamer MSVC x86_64 SDK
- License: GStreamer core is LGPL; plugin licenses vary by plugin.
- Purpose: initial AirPlay video/audio rendering path.
- Packaging note: AirPlay releases must include the required runtime DLLs and plugin directories, and must preserve the relevant notices.

## OpenSSL

- Expected source: vcpkg or CMake `find_package(OpenSSL)`
- License: OpenSSL/Apache-style license, depending on version.
- Purpose: cryptography required by UxPlay AirPlay paths.

## libplist

- Expected source: vcpkg or CMake package
- License: LGPL
- Purpose: Apple property-list parsing used by AirPlay protocol handling.

## Bonjour SDK

- Expected source: `DNSSD_ROOT_DIR` or `C:\Program Files\Bonjour SDK`
- License: Apple Bonjour SDK license
- Purpose: DNS-SD service registration and discovery for AirPlay/RAOP.

## AXTP Runtime

- Location: `third_party/axtp-cpp-runtime`
- Purpose: HID/AXTP transport, protocol, generated RPC, and media host support for the current HID receiver path.
- License: see the files provided inside that directory.
