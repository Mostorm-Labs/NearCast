# NA20/NT10 Touchback: single AXTP session implementation plan

## Header

- Date: 2026-11-10
- Branch: `codex/touchback-rx-joint-debug`
- Design: `docs/superpowers/specs/2026-11-10-na20-nt10-touchback-design.md`
- Scope: generic Axent input session/relay plus NearCast HID sampling/control integration; no AXTP schema or generated artifact changes.

## Implementation status (2026-11-10)

- Implemented tasks 1–4: JSON-free route/producer, same-session adapter and host API,
  authenticated source install/withdrawal, product owner, HID sampler, shared control
  state, simulated consumer and integration tests.
- Windows product suite: 8/8 passed (owner, sampler, UI, HID integration, control host,
  window pause, monitor switch, mixed media).
- Axent affected suite: 6/6 passed, including input route/codec, R2 adapter, host,
  control contract and existing real-adapter fixture.
- Control console: all six package test scripts and TypeScript/Vite production build passed.
- NearCast and Axent dependency-boundary checks passed; diff whitespace checks passed.
- Clean recursive validation completed: full three-protocol RX and affected targets built;
  owner, sampler, HID integration, control host, window pause and monitor switch passed 6/6
  from the final code snapshot. Snapshot commits are validation artifacts only; active
  branch/index are retained. Evidence is recorded in the device integration handoff.
- External integration remaining: map an existing authenticated NA20 media/device message
  to `AxentHost::set_input_source`. The private RTSP link is undocumented; no fields or
  AXTP query are invented. No NA20/NT10 hardware/native/application PASS is claimed.
- Device integration handoff: `docs/superpowers/handoffs/2026-11-10-na20-nt10-input-integration.md`.

## Global Constraints

- Keep the dependency direction NearCast -> Axent -> cpp-runtime.
- Public Axent headers remain JSON-free and must not expose `axtp::*` or runtime transport types.
- Do not add protocol methods, fields, IDs, enums, or alter `input-sample-v1` bytes.
- NA20 relay behavior is byte-transparent; only NT10/native endpoint code interprets typed samples.
- Touch and Mouse remain explicit types; no implicit conversion.
- One authenticated logical session and source binding own the full route. A close or generation fence retires the stream and prevents late frames.
- Existing WebCast media and Touchback behavior remain unchanged.
- Do not restart the running NearCast process during implementation.

## Review Focus

- Session identity and generation fencing are enforced before payload delivery.
- Relay diagnostics distinguish forwarded frames from native/application effects.
- Tests prove exact byte transparency, close/reopen stream retirement, and capability/type checks.
- NearCast integration only consumes Axent contracts and does not include cpp-runtime headers.

## Task 1: Lock the public route contract with failing tests

**Files**

- Add `third_party/axent/include/axent/input/input_route.hpp`.
- Add `third_party/axent/tests/input_route_test.cpp`.
- Update `third_party/axent/CMakeLists.txt`.

**Interfaces**

- `InputStreamCapability`, `InputStreamOpenRequest`, `InputStreamOpenResult`.
- `InputStreamState`, `InputStreamRouteSnapshot`.
- `InputStreamRelay`: open, forward, close, snapshot.
- `InputStreamProducer`: open, send typed `Packet`, close, snapshot.

**Failing test first**

- Build a test that opens one Touch route, forwards a fragmented standard frame, and decodes it at the consumer.
- Assert the forwarded frame bytes are identical to the producer's encoded bytes.
- Assert stale generation, wrong session, unsupported type, and post-close frames are rejected.
- Assert reopening produces a fresh stream id and cannot accept frames from the previous stream.

**Verification**

- Run the new test before implementation and capture the expected compile/failure state.

## Task 2: Implement the Axent in-memory route seam

**Files**

- Add `third_party/axent/src/input/input_route.cpp`.
- Complete the Task 1 CMake target.

**Implementation**

- Validate format, authenticated session, source binding, capability and requested type on open.
- Allocate monotonically increasing stream ids; bind one generation to one authenticated context.
- Forward opaque frame bytes without decoding or rewriting; maintain bounded counters.
- Reject stale stream/generation/session frames and all frames after close.
- Keep producer encoding delegated to existing `encode_frames`.
- Return explicit states and reasons suitable for a provider/control-plane adapter.

**Verification**

- Run `input_route_test` and existing `input_stream_test`.
- Run Axent dependency-boundary test and `git diff --check`.

## Task 3: Add the NearCast product seam without changing WebCast

**Files**

- Add `src/sources/UnifiedInputStreamOwner.h/.cpp` (or the equivalent existing Unified HID owner file if the current tree exposes a suitable seam).
- Add focused NearCast unit/characterization test under the existing test target.

**Implementation**

- Own target/source-binding/generation policy in NearCast.
- Expose only Axent input contracts to product code.
- Gate capture on the route's accepted Touch capability; fence and close on source/geometry/permission changes.
- Report `preparing`, `active`, `paused`, `closing`, `blocked`, and `retired` with forwarded/native/application counters.
- Leave current WebCast Touchback router and media lifecycle untouched.

**Verification**

- Test open/send/close and generation fencing through the product owner.
- Verify no NearCast production include reaches cpp-runtime headers.

## Task 4: Fake NA20/NT10 route and evidence contract

**Files**

- Add a test-only transparent relay/consumer fixture in Axent tests.
- Add evidence assertions for `relayForwarded`, `nativeSubmitted`, and application effect counters.

**Implementation**

- Fake NA20 forwards exact frames on the same logical session.
- Fake NT10 decodes typed packets, enforces max contacts and terminal release, and reports native submission separately.
- No fake result is promoted to a real hardware capability.

**Verification**

- Single/multi-touch Down/Move/Up/Cancel, malformed frame, sequence/generation fence, close/reopen, and route loss.

## Task 5: Build and repository validation

- Build affected Windows targets and Axent tests.
- Run NearCast AXTP boundary check, Axent dependency boundary, `git diff --check`.
- Validate a clean recursive checkout and build with submodules.
- Record external blockers if NA20/NT10 do not yet expose R2 `input.stream` capability and `sourceBindingId`.

## Commit order

1. Axent route contract + tests.
2. Axent route implementation.
3. NearCast owner seam and tests.
4. Fake route evidence tests and documentation update.
5. Validation-only fixups.

Each commit must remain buildable and must not change the generated AXTP or media lifecycle artifacts.
