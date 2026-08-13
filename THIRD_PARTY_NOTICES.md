# Third-Party Notices

This project now contains two dependency profiles:

- The UVC/UAC and HID/AXTP receiver paths remain Windows-native and low-overhead.
- The AirPlay mode uses forked UxPlay source through a git submodule and requires GPLv3-compatible distribution plus additional multimedia and networking dependencies.

## UxPlay / RPiPlay

- Location: `third_party/uxplay`
- License: GPLv3
- Purpose: AirPlay, RAOP, FairPlay, DNSSD, mirroring, audio, and GStreamer renderer implementation for `--source airplay`.
- Status: submodule pinned and linked when `NEARCAST_ENABLE_AIRPLAY_UXPLAY` is enabled and dependencies are restored.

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
- License: GPL-2.0-only or commercial, see `third_party/uxplay/third_party/mongoose/LICENSE`
- Purpose: embedded HTTP/WebSocket support used by UxPlay-side code.
- Packaging note: before distributing an AirPlay runtime that links mongoose into the GPLv3 `nearcast` executable, resolve the GPLv2-only/GPLv3 compatibility issue by replacing mongoose, obtaining a compatible commercial license, or choosing another legally compatible integration path.

## GStreamer

- Expected source: official GStreamer MSVC x86_64 SDK
- License: GStreamer core is LGPL; plugin licenses vary by plugin.
- Purpose: initial AirPlay video/audio rendering path.
- Packaging note: AirPlay releases must include the required runtime DLLs and plugin directories, and must preserve the relevant notices.

## Microsoft Visual C++ Redistributable

- Expected source: Microsoft Visual C++ 2015-2022 Redistributable (x64), official `VC_redist.x64.exe` distribution.
- Bundled version: 14.44.35211.0.
- Purpose: runtime dependency for the packaged GStreamer MSVC x86_64 binaries.
- License: redistribution is governed by the applicable Microsoft Visual Studio license terms. The installer remains Microsoft-signed and is shipped unmodified.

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
