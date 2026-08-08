# HID GStreamer Split A/V Validation

Date: 2026-08-04

## Scope

This record covers the opt-in HID `gstreamer-d3d11` backend after replacing the
shared A/V pipeline and shared command queue with independent audio and video
pipelines. AirPlay/UxPlay rendering and the Axent/AXTP wire contract were not
changed.

Repository:

- Branch: `codex/hid-gstreamer-rebase-v0.1.79`
- Runtime-tested implementation: `bea4a98 refactor(hid): activate split GStreamer backend`
- Axent submodule: `e3eea0aac0a5ddc9045597ffaba620e7dd942872`
- UxPlay submodule: `db1c60a6db1f12fba5ff9224db0f14b9ecc4a4db`

Host:

- Windows 10 Pro 10.0.19045
- Intel Core i5-10400
- Intel UHD Graphics 630, driver `31.0.101.2111`
- GStreamer 1.28.4 from `D:/GitDeps/gstreamer/1.0/msvc_x86_64`
- CMake 4.3.3, Visual Studio 18 2026, Windows SDK 10.0.26100.0

## Real-device run

Device:

- `hid:0581:2582:AW4MWSAE8DB0001596`
- 48 kHz mono AAC audio and H.264 video

Command:

```powershell
build-hid-gst\Release\nearcast.exe `
  --source hid `
  --hid-provider axent-embedded `
  --hid-render-backend gstreamer-d3d11 `
  --fps-cap 0 `
  --hid-gst-playout-delay-ms 300 `
  --hid-media-diagnostics `
  --debug `
  --hid-av-sync-mode independent `
  --log
```

Log:

```text
build-hid-gst/Release/nearcast-20260804-123338-20024-000.log
```

The active projection ran from approximately 12:33:40 until the UI stop action
at 12:46:34. The later log lines are not part of the playback measurement: the
debug stop action intentionally left the AXTP session open while renderer
auto-start was disabled.

Observed steady-state result:

| Metric | Result |
| --- | --- |
| Video input / submit | approximately 30.8 / 30.7 fps |
| Video decode / present | approximately 31.2 / 31.2 fps |
| Presented video frames | more than 23,500 |
| Present interval p50 / p95 / p99 | 32 / 34 / 39 ms |
| MediaCore queue latency p50 / p95 / p99 | 118 / 225 / 229 ms |
| Audio input / submit | approximately 46.8 / 46.8 AU/s |
| Audio decode / sink | approximately 47.4 / 47.4 AU/s |
| Audio access units | more than 35,600 |
| Audio/video backend backpressure | 0 / 0 |
| Audio/video sink dropped | 0 / 0 |
| QoS drops / MediaCore catch-ups | 0 / 0 |
| Pipeline state | audio `PLAYING`, video `PLAYING` |
| Video memory / adapter | D3D11Memory, Intel UHD Graphics 630 on the same adapter |

The user confirmed that audio and video appeared normal in this version and
that a restart also produced sound at session startup. This is a single-host
hardware result, not the final Intel/AMD/NVIDIA or one-hour drift matrix.

## Windows build matrix

All configurations were built in Release and tested from the same implementation
HEAD plus this documentation-only update.

| Configuration | Build | CTest |
| --- | --- | --- |
| AirPlay OFF + HID_GST ON (`build-hid-gst`) | passed | 17/17 passed |
| AirPlay ON + HID_GST ON (`build-matrix-both-20260801`) | passed | 19/19 passed |
| AirPlay OFF + HID_GST OFF (`build-disabled-check`) | passed | 16/16 passed |

The AirPlay-enabled configure output explicitly reported
`AirPlay/UxPlay integration enabled (ON)`. The HID-GStreamer-disabled configure
output explicitly reported that MF remained available.

Covered split-backend tests include:

- `HidGstSplitPolicyTest`
- `GStreamerAudioRecoveryPolicyTest`
- `GStreamerRuntimeSmokeTest`
- `GStreamerAudioCapsTest`
- `GStreamerH264ContractTest`
- `MediaCoreRecoveryTest`

## Remaining hardware gates

- Repeat startup, stop/reconnect and endpoint-recovery tests with the final
  documentation commit built into the executable.
- Complete 1080p25 and 1080p30 runs on Intel, AMD, NVIDIA and hybrid-GPU hosts.
- Run the one-hour A/V drift measurement and verify the `50 ms/hour` target.
- Simulate audio endpoint invalidation and confirm video remains at least 25 fps
  without a freeze longer than 200 ms.
- Verify adapter mismatch and missing-element startup fallback on clean release
  packages.
