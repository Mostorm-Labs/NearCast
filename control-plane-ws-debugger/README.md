# NearCast ControlPlane WS Debugger

Tauri-based debugger for the NearCast ControlPlane WebSocket endpoint.

Protocol references:

- `../docs/CONTROL_PLANE_PROTOCOL.md`
- `../docs/RELEASE_OPT_IN_OPTIONS.md`

## What It Does

- Connects to `ws://127.0.0.1:7020/` by default.
- Waits for AXTP `op=0` hello, then automatically sends `op=2` identify.
- Uses the returned `sid` for AXTP `op=7` method requests.
- Shows `op=8` responses and `op=6` feature-specific events in a filterable log.
- Provides built-in templates for the current `cast.*` ControlPlane methods.
- Provides a raw JSON sender for protocol experiments.

This is an AXTP WebSocket JSON profile client, not a JSON-RPC 2.0 client.

## Run NearCast

Local ControlPlane:

```powershell
.\build\Release\nearcast.exe --log --source all
```

LAN debug, only on trusted networks:

```powershell
.\build\Release\nearcast.exe --control-lan
.\build\Release\nearcast.exe --control-bind 0.0.0.0 --control-port 7020
```

When using LAN mode, connect to the real LAN IP printed by NearCast, such as
`ws://192.168.1.20:7020/`. Do not use `ws://0.0.0.0:7020/`.

## Run The Debugger

Install dependencies:

```powershell
npm install
```

Run as a web app for quick frontend debugging:

```powershell
npm run dev
```

Run as a Tauri desktop app:

```powershell
npm run tauri:dev
```

Build frontend assets:

```powershell
npm run build
```

Build a desktop bundle:

```powershell
npm run tauri:build
```

## Current Templates

- `cast.getStatus`
- `cast.getSession`
- `cast.stopSession`
- `cast.getAirPlayName`
- `cast.setAirPlayName`
- `cast.getAudio`
- `cast.setAudio`
- `cast.setMuted`
- `cast.setAudioDelay`
- `cast.getPinCodeConfig`
- `cast.setPinCodeConfig`
- `cast.setPinCode`
- `cast.getWindowState`
- `cast.setWindowState`
- `cast.getBackendStatus`
- `cast.restartBackend`
- `cast.getFlowControlState`
- `cast.setRenderFps`
- `cast.setVideoStreamParams`
- `cast.setFlowPolicy`

`cast.setVideoStreamParams` accepts `{ "frameRate": 10 }` for the HID
encoder. On an active stream, NearCast closes and reopens the audio and video
streams together; expect a short media interruption and observe
`cast.flowControlChanged` for `closing`, `opening`, and the final state. The
separate reset template sends `{ "resetFields": ["frameRate"] }`; use reset
before setting the same value again when a forced test cycle is required.

## Notes

- The ControlPlane currently has no authentication; keep LAN mode on trusted networks.
- This machine must have Rust and Cargo installed and available on `PATH` before
  `npm run tauri:dev` or `npm run tauri:build` can run.
