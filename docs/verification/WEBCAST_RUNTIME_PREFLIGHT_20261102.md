# WebCast runtime preflight verification — 2026-11-02

## Incident and cause

The receiver started from `build-touchback-msvc/Release` was still configured
against the older `build-airplay27-deps` GStreamer SDK. That SDK has no
`webrtcbin`, although shared rendering and cloud room creation both work.
Sending only a cloud `join`, without an offer or desktop capture, reproduced an
immediate `peer_leave` with `reason=kicked_by_host`. Peer startup failed and the
existing retirement path removed the member. The legacy website instead leaves
the user waiting for its five-second Answer timeout.

The complete pinned release SDK had already been restored in
`build-touchback-sdk`; earlier native-media verification used that SDK in an
independent checkout. Launching the stale development executable was the cause
of this incident. No dependency or protocol pin changed.

## Correction

- Reconfigure the development build to use the restored complete SDK for
  GStreamer, pkg-config, vcpkg and WebView2.
- Check required WebRTC transport and media factories before starting either
  local discovery or cloud signaling. A missing runtime cannot publish a room
  or pairing code. Other enabled product protocols retain their existing
  independent startup behavior.
- Record fixed receiver failure codes in the product log, including the name
  of a missing factory. SDP, ICE, peer identifiers and pairing credentials are
  not included. Existing cloud retirement messages remain wire compatible.

## Evidence

- `WebCastMissingRuntimeTest` removes the real `webrtcbin` registry feature in
  an isolated process. It failed before the correction because the host still
  started. It now passes and verifies no discovery listener, transport start
  or pairing code, plus a bounded missing-factory diagnostic.
- Release receiver and affected test targets built successfully. Ten focused
  tests passed: codec, per-peer router, capability exclusion, discovery policy,
  signaling, native generated media, missing runtime, local fallback, discovery
  endpoint and Unified host integration (134.34 seconds).
- The pre-existing independent recursive checkout was confirmed clean, with
  all six nested commits matching, before applying the patch. Its receiver,
  native-media and Unified integration targets rebuilt; native media, missing
  runtime and Unified integration passed 3/3 (39.69 seconds). Both checkouts
  passed the Axent dependency boundary and whitespace checks.
- Actual headless Edge using the current desktop sender client connected
  through cloud signaling with Answer at about 2.2 seconds from connect.
- Actual deployed `https://cast.nearhub.us/` page received Answer about 812 ms
  after Offer using the complete SDK receiver. Repeating against the repaired
  development executable received Answer after 457 ms, applied it successfully,
  reached WebRTC `connected` and displayed `Start Casting`.

Ignored evidence files are under `build-touchback-msvc`: `receiver-sdk-configure.log`,
`receiver-runtime-red-build.log`, `receiver-runtime-green-build.log`,
`receiver-runtime-suite.log`, `receiver-clean-build.log`,
`receiver-clean-suite.log`, and the local browser Answer probes.

These checks establish runtime readiness and browser signaling interoperability.
They do not establish cross-computer physical screen/audio or touchback acceptance.
The receiver is left running for the user's cross-computer retry; ephemeral
pairing codes are not recorded here.
