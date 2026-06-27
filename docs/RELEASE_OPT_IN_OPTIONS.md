# NearCast Opt-in Runtime Options

This file documents NearCast options that are useful for field diagnostics but are not part of the quiet default product mode. Keep these options explicit because some of them expose local control surfaces or increase logging.

## Default Startup

```powershell
.\nearcast.exe
```

Without `--source`, NearCast starts all compiled production receivers except legacy UVC. Current release builds include HID and AirPlay when AirPlay dependencies are bundled.

## File Logging

```powershell
.\nearcast.exe --log
```

Writes `nearcast-YYYYMMDD-HHMMSS-PID.log` beside `nearcast.exe`, or falls back to `%LOCALAPPDATA%\nearcast\logs`. Use this for production issue reports. Normal product runs may omit it to reduce disk activity.

## ControlPlane WebSocket

Default:

```text
ws://127.0.0.1:7020/
```

The unified ControlPlane is local-only by default. It uses the AXTP WebSocket JSON profile, not plain JSON-RPC 2.0.

Enable LAN debugging explicitly:

```powershell
.\nearcast.exe --control-lan
.\nearcast.exe --control-bind 0.0.0.0 --control-port 7020
```

When LAN debugging is enabled, the log prints usable URLs such as:

```text
Cast ControlPlane LAN debug URL: ws://192.168.1.20:7020/
```

Connect from another machine with the printed LAN IP, not `0.0.0.0`. Windows Firewall may need to allow `nearcast.exe` or TCP port `7020`.

Security note: the ControlPlane is currently unauthenticated. Use LAN listening only on a trusted network and turn it off for normal production use.

Useful control methods include:

- `cast.getStatus`
- `cast.getSession`
- `cast.getBackendStatus`
- `cast.getFlowControlState`
- `cast.setRenderFps`
- `cast.getPinCodeConfig`
- `cast.setAirPlayName`
- `cast.stopSession`

See `docs/CONTROL_PLANE_PROTOCOL.md` in the source repository for full message examples.

## HID Render FPS Cap

Default HID present cap:

```text
25 fps
```

Set at startup:

```powershell
.\nearcast.exe --fps-cap 30
.\nearcast.exe --hid-fps-cap 30
.\nearcast.exe --fps-cap 0
.\nearcast.exe --hid-max-video-frames 16
```

`0` means uncapped. The accepted range is `0..240`. This caps HID presentation; it does not force the sender upload frame rate. At runtime, `cast.setRenderFps` can change the same cap without restarting NearCast.

`--hid-max-video-frames <0..4096>` sets the HID MediaCore video queue frame limit at startup. The default is `32`. `0` disables the frame-count limit while leaving byte limits, late-drop, and keyframe resync behavior active. `cast.getFlowControlState` reports this as `videoQueueLimitFrames`; the left-top stats overlay also shows the current queue, limit, and observed max when enabled.

## HID Realtime Flow Control

Default HID flow policy:

```text
mode=conservative
maxQueueLatencyMs=800
catchUpTriggerMs=1200
catchUpRecoveryBufferMs=30
hidDrainMode=adaptive
audioOverflowMode=drop-and-summarize
```

`conservative` is an intentional behavior change from the old queue-preserving strategy. When HID video or USB report queues fall clearly behind, NearCast may jump to a newer keyframe and reset the video decoder clock so latency can recover instead of growing forever. Use `off` only for A/B comparison or emergency rollback.

Set at startup:

```powershell
.\nearcast.exe --hid-flow-mode off
.\nearcast.exe --hid-flow-mode conservative
.\nearcast.exe --hid-flow-mode realtime
.\nearcast.exe --hid-max-queue-latency-ms 800
.\nearcast.exe --hid-catch-up-trigger-ms 1200
.\nearcast.exe --hid-catch-up-recovery-buffer-ms 30
```

At runtime, `cast.setFlowPolicy` can update HID `mode`, `targetRenderFps`, `videoQueueLimitFrames`, `maxQueueLatencyMs`, `catchUpTriggerMs`, and `catchUpRecoveryBufferMs`. `cast.setRenderFps` remains the short form for `targetRenderFps`. AirPlay and UVC do not use this HID MediaCore policy.

## Source Selection

```powershell
.\nearcast.exe --source all
.\nearcast.exe --source hid
.\nearcast.exe --source airplay
.\nearcast.exe --source uvc
```

If `--source` is omitted, it behaves like `all`, but legacy UVC is not started by default. Use `--source uvc` only for explicit UVC diagnostics.

## HID Diagnostics

```powershell
.\nearcast.exe --debug
.\nearcast.exe --hid-ws-port 7010
.\nearcast.exe --hid-ws-port 0
.\nearcast.exe --hid-no-auto-keyframe-on-drop
```

- `--debug` keeps the HID render/debug UI visible and enables more frequent diagnostics.
- `--hid-ws-port 7010` enables the legacy HID AXTP media bridge on localhost.
- `--hid-ws-port 0` disables that legacy HID WebSocket port.
- `--hid-no-auto-keyframe-on-drop` disables best-effort keyframe recovery requests after drop bursts.

## AirPlay Diagnostics

```powershell
.\nearcast.exe --source airplay --airplay-name nearcast
.\nearcast.exe --airplay-name "Meeting Room"
.\nearcast.exe --airplay-password 1234
.\nearcast.exe --airplay-no-audio
.\nearcast.exe --airplay-debug
.\nearcast.exe --airplay-trace-packets
```

- `--airplay-name` sets the advertised receiver name at startup.
- `--airplay-password` sets a fixed 4-digit AirPlay password. Without it, NearCast/UxPlay can show a random 4-digit password toast.
- `--airplay-no-audio` disables AirPlay audio.
- `--airplay-debug` enables UxPlay/GStreamer discovery, session, and renderer diagnostics while suppressing per-packet RTP trace data.
- `--airplay-trace-packets` also enables packet-level UxPlay RTP trace logging. Use it only for short captures because it is intentionally noisy and can affect runtime performance through formatting and file logging.

AirPlay discovery requires Bonjour/mDNSResponder. Release packages bundle Bonjour installers under `runtime\bonjour` when available; NearCast starts an existing Bonjour service or installs it once if missing.

## Diagnostic Launcher

Common HID + AirPlay diagnostic startup with uncapped HID rendering:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\Run-nearcast-Diagnostics.ps1 --log --airplay-debug --fps-cap 0 --airplay-name "nearcast"
```

The diagnostic launcher sets up dependency probing and crash dump collection around `nearcast.exe`. Use it for structured issue reports or clean-machine AirPlay dependency checks.

If launching `nearcast.exe` directly from the release directory, use the equivalent command:

```powershell
.\nearcast.exe --log --airplay-debug --fps-cap 0 --airplay-name "nearcast"
```
