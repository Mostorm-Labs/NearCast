# Task 5 implementation report

Status: DONE_WITH_CONCERNS

## Files changed

- `src/control/ControlPlane.h`
- `src/control/ControlPlane.cpp`
- `src/App.cpp`
- `src/sources/EmbeddedAxentSource.h`
- `src/sources/EmbeddedAxentSource.cpp`
- `tests/control_plane_broker_test.cpp`

## RED

- `cmake -S . -B /tmp/nearcast-build-task5 -DNEARCAST_BUILD_TESTS=ON` — expected platform limitation: configuration failed because macOS has no Windows RC compiler (`No CMAKE_RC_COMPILER could be found`).
- The new broker assertions were added before implementation; the expected pre-change failures were missing `cast.getDevices`/`cast.selectDevice`, endpoint bindings, and destination validation.

## GREEN/refactor

- `c++ -std=c++17 -I/tmp/fakewin -Isrc -Ithird_party/axent/include -Ithird_party/axent/third_party/axtp-cpp-runtime/include -Ithird_party/axent/third_party/axtp-cpp-runtime/third_party/json/include -fsyntax-only tests/control_plane_broker_test.cpp` — passed (syntax-only; a temporary Windows type stub was required on macOS).
- `git diff --check` — passed.
- `RC=/usr/bin/true cmake -S . -B /tmp/nearcast-build-task5b -DNEARCAST_BUILD_TESTS=ON` — expected Windows-only limitation; project intentionally rejects non-Windows hosts.

## Boundary/diff checks

No NearCast production file includes cpp-runtime headers or generated IDs. Standard endpoint routes resolve by public Axent route name with `protocol_id = std::nullopt`; only the two explicitly private product routes use private IDs. `git diff --check` passed. PowerShell boundary scan was unavailable because `pwsh` is not installed on macOS.

## Commits

- `c96a0337e168ca9acc53f551de98624089da0c6e` — `nearcast: wire native AXTP endpoint relay`
- `76f9164a2ac8568fb0d735a8af9fe90e4a789ba3` — `test: cover native endpoint relay routing`
- `c2197cbc2ec14b0f84bc43aa10f19afea2578d4f` — `test: exercise deferred endpoint routing lanes`
- `a89b9b9445573092d419fae3b60fb17554a8f52d` — `test: assert deferred replies stay on origin client`

## Self-review

ControlPlane now validates `m.dst` for every synchronous `cast.*` route, registers `device.getInfo` and `video.requestKeyFrame` as deferred endpoint handlers, and returns `AxentHost::call_endpoint()` operations without waiting. Metadata-free requests use the persistent installation source and selected eligible endpoint; routed requests preserve source metadata and fail closed for unknown/offline/ineligible/ambiguous destinations. Product inventory/select callbacks expose existing EmbeddedAxentSource inventory state. App shutdown already stops ControlPlane before the embedded source, and stopped hosts return completed unavailable operations safely.

## Concerns/limitations

Windows-native ControlPlane and WebSocket targets could not run on macOS. Full runtime routing, response reversal, and cross-client deferred correlation therefore require Windows CI validation.

## Round 1 fix report

Added deterministic broker coverage using a real public `AxentHost` with its mock adapter, including metadata-free endpoint dispatch, unknown-destination fail-closed behavior, and product inventory/select route calls. Extended the WebSocket characterization with native AXTP `m.src`/`m.dst` requests, wrong local cast destination rejection, and response metadata reversal assertions.

- `c++ -std=c++17 -I/tmp/fakewin -Isrc -Ithird_party/axent/include -Ithird_party/axent/third_party/axtp-cpp-runtime/include -Ithird_party/axent/third_party/axtp-cpp-runtime/third_party/json/include -fsyntax-only tests/control_plane_broker_test.cpp` — passed.
- `git diff --check` — passed.
- Windows CMake/CTest and live WebSocket execution remain unavailable on macOS (RC compiler and Windows-only project guard); `pwsh` boundary scan is also unavailable.
- `c++ -std=c++17 ... -fsyntax-only tests/control_plane_websocket_characterization_test.cpp` — passed with temporary Windows and IXWebSocket include paths; runtime execution remains Windows-only.

## Round 3 fix report

Corrected deferred-reply isolation assertions to check the non-originating WebSocket client (`passive`) after A completion, while retaining the originating-client response and reversal checks. Removed the duplicate installation source callback and unused adapter-state parameter.

- `c++ -std=c++17 -I/tmp/fakewin -Isrc -Ithird_party/axent/include -Ithird_party/axent/src -Ithird_party/axent/third_party/axtp-cpp-runtime/include -Ithird_party/axent/third_party/axtp-cpp-runtime/third_party/json/include -Ithird_party/axent/third_party/IXWebSocket -fsyntax-only tests/control_plane_websocket_characterization_test.cpp` — passed.
- `git diff --check` — passed.
