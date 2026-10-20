# AirPlay same-name protocol verifier (AP-U00 C2)

This is an **opt-in, metadata-only engineering service**, not Unified AirPlay
presentation and not a product default. Existing NearCast Host/CLI integration
does not instantiate it. Current live HID/Unified receiver is left unchanged.

## Implemented flow and ownership

```text
one receiver identity / one name (RAOP + AirPlay DNS-SD registrations)
  -> bounded HTTP transport candidates (3*N+4, each integer N=1..16)
  -> per-transport pairing/FairPlay/PIN/Digest state
  -> completed pair-verify -> verified peer public key
  -> validated initial SETUP -> external session_begin reservation
  -> opaque service session ID + generation
  -> this connection's NTP / audio RTP / mirror TCP workers
  -> borrowed, session-aware encoded media + recovered timestamps / format
  -> external observer (probe counts only; no renderer or audio sink)
```

Transport candidates are not authenticated senders or media slots. Declared
`deviceID`, model and name are **untrusted claims**, even after pair verification.
Pair-verify proves possession of a signing key, not a trusted-user ACL; product
authorization must still be enforced by the future admission owner. Distinct
verified peers with identical claims do not alias. Admission receives a proposed
opaque ID/generation for reservation; only acceptance publishes a logical media
session. Refused proposal IDs are discarded and never carry media. Generations
advance on new initial SETUP attempts after complete teardown. IDs do not reset
on service stop/start. Socket/IP is never exposed as session ID.

The protocol library's new mode is explicitly enabled before `raop_init2` and
requires the per-transport factory and begin/end callbacks. Without enablement,
Legacy retains its single-client/nohold policy and renderer ownership. The
concurrent mode does not let HLS/HTTP `/stop` affect another sender: those
non-CSeq requests receive 501. An unadvertised test service returns 503 for
`/info` instead of dereferencing missing discovery metadata.

Initial SETUP validates pair verification, key lengths, FairPlay prerequisites
and timing configuration before reserving a session. An active session rejects
repeated crypto SETUP or reauthentication with 409 rather than overwriting its
children. Refusal reserves no media workers. Full teardown/disconnect joins
that connection's children, flushes and closes exactly once before callback
scope release. Partial track teardown and FLUSH do not close another session.
Stop joins HTTP before DNS-SD unregister frees metadata borrowed by `/info`.
Lifecycle calls require one serialized external owner and cannot run inside a
callback. Worker callbacks must be bounded/nonblocking/noexcept.

NTP stop also rechecks the running predicate while holding the wait mutex,
before its timed wait. A stop signal arriving during UDP receive cannot be
lost and followed by an extra three-second sleep. Normal three-second polling,
socket receive timeout and synchronization calculations are unchanged. The
worker is still joined before its socket/state is released.

The observer owns logical admission. `capacityPreset` derives a **transport
budget only**, not a second independent product limit. The headless probe's
observer accepts at most N and **rejects new when full**. This is deliberately
not the product's shared HID/AirPlay FIFO policy. Integration with that shared
admission owner remains AP-U01/AP-U03 work, and must use the same product preset.

2026-10-19 capacity amendment: the reusable core accepts any integer 1..16,
independently of product choices 1/2/4/9/16. The legacy `capacityPreset` field
name is retained for source compatibility; it no longer restricts core inputs
to a product-choice list. Zero and values above the current hard limit fail
before allocation or arithmetic. Generic numeric support is not hardware
qualification. Historical preset test records below retain their original scope.

## Receiver-driven withdrawal (2026-10-19)

Unified FIFO emits `RetentionAction::Disconnect` only after presentation cutover.
The explicit AirPlay Unified entry now drains that owner queue and dispatches each
AirPlay intent through `ApplyAirPlayPresentationRetention`. The provider resolves
the exact runtime session generation to an opaque protocol id/generation, fences
and drops queued ingress immediately, then asks `requestDisconnect` to shutdown
only that control transport. Native HTTP owner performs the usual media-child
joins, final flush, exactly-once session end and callback release. No global
`raop_control_stop` or disconnect-all fallback is used. Receiver-side explicit
Stop can use the same per-session route; normal product Host/ControlPlane wiring
remains outside the independent validation entry.

The transport registry is protected while selecting/shutting down a current
connection, but never while destroying callbacks or joining workers. An explicit
close intent ensures retirement does not depend on socket readiness. Initial
eight-byte request classification is incremental: a partial prefix cannot block
other peers or lifecycle work. Matching the exact current id/generation also
latches this transport against reuse; stale ids cannot close a later session.
Lifecycle owners serialize disconnect against start/stop. Success is a shutdown
request, not proof of delivery or of the physical Apple UI state; `closed` and
snapshots confirm local completion, physical sender behavior needs verification.

Pause, static video, format/orientation changes, FLUSH and KeepStandby are not
receiver Disconnect intents and must not trigger this route. A future mixed host
must own/drain retention once and route by protocol; providers must not each
consume the global queue independently. No authentication, clock mapping, audio
policy or capacity/default change is part of this fix.

## Optional per-casting random password (C2P, corrected by C2P2/C2P3)

The existing product CLI's bare `--airplay-password` means a random four-digit
password (supplying four digits there means fixed). The **headless probe** now
accepts the bare random form only, with an explicit `--password-file` display
path. This does not wire the product Host to this service or promote a default.

`Config::randomPassword` installs verified-peer password-attempt callbacks
and uses UxPlay's random-password declaration (mode 3, `pw=false`, RAOP
`sf=0x4`), not its fixed-password declaration (mode 2). The session service
advertises legacy pairing (feature 27) in both modes: unlike single-client
UxPlay's bare `-pw`, verified signing-key identity is mandatory here for
per-sender state and pending-password reattachment after TCP reconnect.
`pw=false` here does **not** disable authentication: initial verified-peer
SETUP still returns native Digest 401 and generates the per-casting code.
The previous `pw=true` declaration described a fixed password even though
none exists at startup; actual Apple UI ordering still requires hardware
verification. The no-password profile remains unchanged. `/info` and
both DNS-SD registrations use the same discovery metadata.
The C2D1 physical trace found two successful `fp-setup` responses followed by
unverified `SETUP` 470, before code generation. C2R corrects the prior random
mode's feature-27-clear declaration; it does not remove the verified-peer gate
or relax Digest/FairPlay checks. A real-process peer now follows advertised
pairing capability before SETUP; local success is not proof of Apple UI
compatibility, which still needs the bounded physical test.
A new attempt receives a cryptographically random four-digit code before
initial SETUP can admit media. Pending secret ownership is **not a TCP scope**:
iOS can keep its password dialog open after the control TCP has closed.
The same completed pair-verify signing key reattaches to the pending attempt
on a new TCP; claims/IP cannot attach it. Each TCP still gets its own Digest
nonce and old Authorization replay is rejected. A's challenge and failed
attempts do not mutate B. Five failed Authorization attempts rotate only that
peer's code/challenge; reconnect alone does not rotate it. Each complete
casting teardown invalidates random-password authorization, including on a
reused control TCP. FLUSH/pause and partial track teardown do not do so. An
authenticated candidate refused only for capacity can retry before its first
admission. Fixed-password and Legacy behavior remain unchanged. Independent
random draws may have the same digits by chance; fresh authorization/nonces
are mandatory, not globally unique four-digit codes.

The observer receives a **secret** `ProtocolPasswordChallenge` with opaque
authentication-attempt/challenge handles (the field remains `candidateId` for
compatibility). They are not transport IDs, trusted-user ACLs or logical media
slots. Successful authentication consumes the attempt even before media
admission; a refused authenticated TCP can retry admission without bypassing
capacity. Authentication, expiry and stop dismiss codes; TCP close alone does
not. A new casting after full teardown gets new attempt/challenge handles even
on the same TCP. Consumers must not forward codes to telemetry or diagnostics.
Password callbacks are bounded, serialized and must not re-enter service APIs.
The probe's main thread writes current passwords to the private display file,
removes consumed/expired
ones and clears it on exit. JSONL includes authentication status/handles only.
Use an operator-only directory outside published artifacts for **both** this
file and receiver PEM; never publish/commit their contents or secret hashes.
The file must be new and writable before the service can advertise.
Windows probe/test executables link OpenSSL Applink privately for native
FILE-backed PEM access. A regression creates a real private receiver key,
restarts the service and requires the same public key after reload; memory-only
identities cannot cover this startup path.

The service retains at most `3*N+4` pending verified-peer attempts (max 52),
separate from media admission and active sockets. Overflow returns 503 without
evicting another waiting user's password. The fixed monotonic deadline is
120 seconds by default (`passwordAttemptTimeoutSeconds`, range 1..600); TCP
reconnect and failed input do not extend it. The external owner must call
`poll()` for timely timeout display updates (the probe does this every 250ms).
Request/result paths also enforce expiry independently of polling. Native
Digest uses a request-local copy, then result revalidation rejects expired,
rotated or consumed state; a provider cannot promote a failed native Digest.
The provider also returns a nonzero challenge-generation handle. A changed
handle invalidates that TCP's old nonce even if the four random digits repeat;
a deterministic same-digits/different-generation regression covers this edge.
Cancellation of a phone dialog is not a protocol signal we currently receive:
an unconsumed password can remain until its deadline, including after UI cancel.
Do not pretend a TCP close proves cancellation, or retain only an invalid code
in the display as a workaround. Legacy/shared password state stays unchanged.

For a coordinated, bounded hardware run add:

```text
--airplay-password --password-file <private-directory>/passwords.txt
```

Connect A first, read its displayed candidate's code, authenticate, then add B
to the same receiver name. Both senders must coexist. End A's screen mirroring
and reconnect: require a fresh password prompt while B's counters continue.
Password prompts/caching are Apple-device behavior still requiring hardware
evidence. There is still no receiver playback window/audio in this probe.

`AirPlayProtocolProbeFlowTest` launches the actual advertised probe with its
real private display file and a real loopback crypto/Digest peer. A test-only
DNS-SD library intercepts external publication, but the real Bonjour codec
produces the captured TXT bytes. It checks both advertised TXT records and
`/info`, absent startup passwords, generation, file delivery, reconnect
retention, rejected wrong/replayed credentials, successful displayed-code
authentication, consumption, subsequent casting and fail-closed display
startup. This automated test does not publish to the LAN or substitute for
iPhone/iPad discovery and UI validation. Private fixtures are operator-only
and no codes or PEM contents enter test output/evidence.

## Sanitized control-path diagnosis (C2D1)

### Explicit Unified integration entry (NC-APU-01-02A)

`AirPlayUnifiedReceiver` reuses the safe bounded CLI/private password display
but selects real Unified video/audio output. An injected `AirPlayReceiverProvider`
copies borrowed media into bounded per-session queues; one worker performs
graph operations without holding callback locks. Restored local-NTP nanoseconds
map once into the shared clock, without HID cursor PLL. The same runtime owns
single/50-50 layout and SingleFocus; there is no UxPlay renderer or second mixer.
The explicit `--synthetic-output` option is for headless automated tests only;
unlike HID's synthetic fixture path, it still uses real encoded branches.

Supported negotiated audio is 44.1-kHz stereo PCM S16LE, ALAC/352, ADTS AAC-LC/1024,
and raw AAC-ELD/480 with UxPlay's existing codec configuration. Unknown formats
are rejected/counted, not treated as ADTS. Codec availability and real Apple
audio/quality still need hardware confirmation. Source dimensions are retained;
do not infer crop rectangles. No recording, SDK replacement, default promotion,
or claim that normal NearCast Host/ControlPlane wiring, full-capacity sender
eviction, HID+AirPlay privacy controls or high-capacity hardware is complete.
The user explicitly deferred the separate dual-protocol physical probe to
Unified integration; automated protocol/auth regressions remain required.

`Config::controlDiagnostics` defaults to false. The explicit headless probe
enables it and emits `protocol-control` JSONL events through its existing
bounded queue/main-thread drain. Native log level remains ERR; do not enable
raw DEBUG to obtain handshake evidence. This is observation only: existing
pair-verify, Digest, 501/470/401 responses and admission are unchanged.

Each accepted control transport has a process-local `connectionId`, separate
from media-session IDs and verified identity. `requestNumber` is a monotonic
counter for that transport, not the sender's CSeq. Events are `opened`, parsed
`request`, constructed `response`, and `closed`. A response event does not
prove bytes reached the phone. The native callback passes enums, numbers and
booleans only: method/path/protocol classes, status, CSeq/Authorization presence,
peer verification, password authentication and media-active state. Unknown
input is `other`; raw paths, header values, bodies, addresses, credentials and
key material never cross this diagnostic seam. Raw peer public-key hex is also
omitted from the probe's ordinary samples; verified identity remains in the
service API for actual session ownership.

Interpret absence narrowly: no password event is not proof of no TCP arrival.
`opened` without a parsed request cannot distinguish waiting clients from
incomplete/malformed input. Parse failures before `conn_request` are not
instrumented. The queue reports `event-overflow` if it loses events; gaps must
not be interpreted as absent traffic. There is no media capture, packet trace,
auth bypass, HTTP/HLS enablement or product-default promotion.

The process regression checks actual 200/501/470/401 responses, correlated
connection/request IDs across reconnect, auth-state transitions and adversarial
path/header/body/Authorization canaries. The normal service regression requires
zero diagnostic callbacks without opt-in. These tests do not establish which
requests a real iPhone sends; the bounded physical run supplies that evidence.

## Media contract and limits (unchanged)

- Audio: original negotiated compression type `ct`, samples/frame, 64-bit
  `audioFormat`, screen/media flags; UxPlay currently uses 44.1 kHz. Do not
  label every packet ADTS. Codec-specific decoder config still needs the
  future adapter's verified support matrix.
- Video: decrypted Annex-B units (may include SPS/PPS), H264/H265 codec
  notifications and reported source/display dimensions. The probe advertises
  H264, not H265. Width/height are not detected active/crop rectangles. PAR,
  crop, explicit keyframe and duration remain unavailable at this seam.
- Source remote NTP and protocol-recovered local NTP are preserved in ns;
  validity requires actual NTP observations. No product clock mapping,
  timestamp rebase, HID PLL, decoding or sample-rate conversion occurs here.
- Buffers are borrowed until callback return. Consumers must copy/transfer
  within their bounded ingress and reject closed IDs/generations. Snapshot
  counters are diagnostic observations, not an atomic cross-module transaction.
- Probe event queue is bounded at 64 entries, diagnostic text at 255 bytes;
  overflow is explicit. Worker callbacks do no console/file writes. Samples
  carry decimal-string 64-bit identities/times/formats to avoid JS rounding.
- This is trusted-LAN diagnostics, **not hostile-network qualification**.
  Existing parser/resource-hardening limits, partial native `void` startup
  APIs, optional PIN/SRP interoperability and full DNS-SD failure-path ownership
  are not all qualified by these tests. In particular the existing DNS-SD
  library frees name/address on final successful unregister, but retains that
  allocation if registration never succeeds; this one-shot probe exits on
  startup failure (OS reclaims it). A reusable product discovery owner needs
  its own failure-path cleanup regression before final integration.

## Automated verification

`AirPlayProtocolServiceTest` uses real sockets and real Ed25519/X25519
pair-verify, not mocked authentication. It interleaves fixed-password challenges,
malformed/replayed Digest and random-PIN retry rotation, and preserves Legacy
second-client rejection. It sends a synthetic FairPlay envelope plus encrypted
UDP audio and TCP mirror packets using distinct keys, checks exact decrypted
audio bytes, video Annex-B identity, separate recovered clock values, negotiated
format/size, A teardown/B progress and new session generations. It exercises
real N+1 logical admission for N=1/4/9/16, disconnect/retry, occupied listener
rollback, partial core destruction and service restart.
Password regressions use the same signing identity with fresh ephemeral keys
and TCPs: pending display survives close, same peer reattaches, old nonce/Digest
is refused, fixed deadline is not extended, consumed/expired attempts cannot
be replayed, a bounded pool refuses overflow and a provider cannot bypass
native Digest verification. Different signing keys with identical claims stay
isolated. No test claims Apple UI interoperability from synthetic peers.

`UxPlayNtpStopTest` compiles the actual NTP implementation with test-only OS
boundary barriers: it holds a completed receive, waits for the real stop
signal, then releases the worker and requires join within one second. There
are no production hooks or timing sleeps selecting the race. It also checks
UDP port release, repeated stop and restart; the original protocol response
deadlines and worker lifecycle regressions are not relaxed.

The synthetic elementary payloads test protocol decryption/routing, **not codec
decode quality or Apple-device interoperability**. Automated tests do not
register Bonjour. Seven probe argument/help tests never start discovery and
reject implicit/unbounded launches. Native-worker and existing product tests
remain required. Evidence: `artifacts/airplay-session-service-20261016`.

## Manual iPhone + iPad test (pending, not auto-launched)

Build `AirPlayProtocolProbe` in Release with AirPlay enabled. Ensure its
libplist/OpenSSL and DNS-SD DLL directories are on PATH, using the configured
prebuilt dependencies. Use a **new test name and a private-key file under a
new evidence directory**; never reuse the live receiver's name, key or port.
The key file is receiver-private state and must not be published as evidence.
Empty key paths are accepted only for deterministic, non-advertised tests.

Example, after explicit operator coordination:

```powershell
& .\build\Release\AirPlayProtocolProbe.exe --run `
  --name 'NearCast AirPlay Protocol Test' --key-file '<new-private-path>\receiver.pem' `
  --capacity 4 --seconds 600 > '<evidence>\trace.jsonl' 2> '<evidence>\stderr.txt'
```

1. Connect iPhone A and iPad B to that **same name**, not two names. There is no
   playback window or receiver sound in this probe; use session-specific media
   counters, valid recovered time and format records as technical evidence.
2. Both independently play distinct moving/audio content. Check two verified
   session IDs, both audio/video counters/times advancing and actual formats.
3. Pause A about 10 s and resume; B must continue without a close/reset. Record
   operator time. A's pause may legitimately stop its source packets.
4. Disconnect A while B continues; A closes once, B identity/format/time/counters
   continue. Reconnect A; its old generation must not return.
5. Disconnect both, let bounded probe finish, preserve JSONL/stderr, source/binary
   hashes and operator observations. Do not claim audible quality from counters.
   The probe stops only its own service; it never restarts NearCast.

DNS-SD announcement, actual Apple handshake/codec compatibility, independently
recovered clocks and stream isolation all require this hardware run. Failure
must be reported as observed, not bypassed by advertising multiple receiver
names or by disabling verification. A count of two does not qualify 4/9/16
physical media streams. AP-U00 remains hardware-pending; shared presentation,
audio policy/decoder support and mixed HID+AirPlay testing remain later slices.

### 2026-10-19 opt-in mixed validation entry

The prior AP-U00 scope text above is historical. The current explicit
`AirPlayUnifiedReceiver --with-hid` entry can start real Axent ingress beside
the service and inject both providers into the same product runtime. It uses
public Axent contracts and the existing NA20/H265 compatibility configuration,
48kHz mono HID audio and existing session-health settings. It does not create a
second media graph or start the Legacy UxPlay renderer.

The common owner drains retention once; exact session/generation routing calls
the appropriate provider. HID host stop releases only its leases, never the
shared runtime. Displaced physical online generations are fenced until an
offline/online transition, without changing the old HID-only provider's retry
policy. Candidates do not count as additional displayed slots.

This remains an explicit bounded validation entry, not a completed normal
App/ControlPlane migration. Password/teardown optimization is deliberately
deferred by the user. Physical mixed decoding, audio quality and hotplug must
be confirmed independently from synthetic or counter-based test observations.
