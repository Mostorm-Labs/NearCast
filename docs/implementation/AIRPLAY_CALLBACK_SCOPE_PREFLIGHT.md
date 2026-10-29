# AirPlay callback ownership preflight

Date: 2026-10-15. Slice: NC-APU-00-C1 within the
[AirPlay Unified plan](AIRPLAY_UNIFIED_PRESENTATION_IMPLEMENTATION_PLAN.md).
Status: **Media/service-worker lifetime corrections are locally implemented;
product enablement still awaits the remaining AP-U00 work.** The factory remains disabled. C1 transport callback ownership alone
does not complete AP-U00 or qualify the embedded multi-sender service.
Package: [.aegis/packages/NC-APU-00-C1](../../.aegis/packages/NC-APU-00-C1/package.json).
UxPlay source result: `e8fe7609681974751890f16195091736535f8e10`.

## Implemented boundary

UxPlay's RTP/NTP/mirror objects were already per connection, but received copies
of one service callback table and userdata. Connection handlers and the final
video flush also called that service context. This made a session-aware embedded
consumer unable to distinguish which transport produced a callback.

The optional `raop_set_callback_factory` interface now supplies a complete table
for each accepted transport. It is configured before `raop_init2`; changing it
after that point is rejected. Without a factory, callbacks still use the original
service userdata and the Legacy admission/output behavior is unchanged.

Lifecycle:

```text
pairing/crypto transport resources prepared
  -> factory create (zeroed output table)
  -> validate required audio/video callbacks
  -> connection-init notification and HTTP publication
  -> connection handlers / RTP / mirror / NTP use this table
  -> connection-destroy notification (existing ordering retained)
  -> protocol child stop/join (including self-exited workers)
  -> final connection flush returns
  -> factory release
```

Factory failure owns its rollback; a successful factory result with an invalid
table is released without publishing the connection. Service-wide PIN/audio/stop
controls remain service-wide. No buffer lifetime, PTS, decoder or rendering
behavior is changed. The API inherits the protocol callbacks' existing validity
requirements; consumers must implement the callbacks used by their protocol mode.
Callbacks must not throw or synchronously destroy their owning service.

## Test scope and oracle

`UxPlayCallbackScopeTest` runs the actual RAOP accept/request/close machinery on
an ephemeral listener, with loopback clients and no discovery advertisement or
renderer. It does not change firewall rules or attach to the running product.
The listener uses the existing HTTP core's bind behavior, not a new loopback-only
production bind option. The disposable pairing identity stays in memory.

The original implementation fails the distinct-context assertion. The new path
checks two distinct contexts, refusal and invalid-table rollback, A-only close /
flush / release, B's surviving RTSP feedback, final release order and unchanged
Legacy callback counts. Trace identities are transport-local test labels, not
sender IDs. Tests do not claim to exercise encrypted media or authenticate two
senders. RTP/NTP child callback-table wiring is additionally source-audited; its
real media behavior remains part of the later protocol-service test.

Local evidence is under `artifacts/airplay-callback-scope-20261015` (RED, GREEN,
lifecycle trace, full Windows regression and independent recursive checkout).
This local engineering result is not independent Gate evidence or capability
promotion. The production runtime does not enable the new factory yet.

## Worker-teardown finding and C1R correction

The source audit found a gap in the existing child-stop APIs, not a reproduced
crash in the live product. In the old `lib/raop_rtp_mirror.c`, the worker sets `running`
false before invoking its final `conn_reset` / unsupported-codec callbacks.
`raop_rtp_mirror_stop` returns early when `running` is false even if `joined` is
still false, and `destroy` then frees the worker. Consequently, returning from
the old destroy API does not establish callback quiescence. Releasing newly
owned userdata immediately afterwards could race that final callback.

Audio RTP and NTP had the same running/joined coupling. Unsupported-codec
handling also called mirror stop from its own worker; merely removing
`!running` could introduce self-join.

The C1 callback-scope loopback test starts no media workers and cannot detect this race.
Passing it, or full CTest, must not be reported as satisfying child-thread lifetime
safety. The frozen C1 package omitted the needed worker files and active-worker
oracle. This is a `TASK_PACKAGE_DEFECT` / `NEW_HIGH_IMPACT_FAILURE_MODE`, requiring
P31 scope/oracle correction before further production mutation, not a silent
extension of C1 or a claim that AP-U00 is done.

The user authorized continuing this repair. The corrected frozen package is
[NC-APU-00-C1R](../../.aegis/packages/NC-APU-00-C1R/package.json), anchored at
parent `80904f8d77eb6107d4176a60976350d1e9f6d97c` / UxPlay
`e8fe7609681974751890f16195091736535f8e10`. The old package is preserved.

Correction: external stop joins any outstanding worker regardless of `running`;
the unsupported-codec worker closes/invalidates its listener and emits reset
without calling owner-side stop. Socket cleanup and audio buffer flush remain
after join. A failed thread creation restores stopped/joined state and releases
the allocated sockets, avoiding a join on an invalid handle. No thread-wrapper,
protocol clock/media/retry, authentication or admission behavior was changed.

`UxPlayWorkerTeardownTest` uses real sockets and workers. An abortive TCP close
holds the final `conn_reset` callback on a barrier while another thread destroys
the mirror. The old implementation **failed** by returning during that callback.
The candidate must wait until release. A real empty codec header similarly holds
`video_reset`, proving unsupported-codec exit reaches the callback without
self-join and external destruction waits. Ordinary audio/NTP terminal logger
barriers, repeated stop/restart, port rebind and socket-start failure cleanup are
also covered. Expected reset/codec/bind error messages are injected test outcomes.

Lifecycle calls remain serialized by the connection owner. Arbitrary concurrent
start/stop/destroy calls and synchronous destruction from a callback are not
newly supported. Thread-creation failure rollback is source-audited, not OS
resource-exhaustion fault-injected. Only the Windows build is run here; no claim
of POSIX runtime verification. The native worker test does not authenticate or
decode sender media, and does not itself exercise factory release; combined with
the existing connection flush/release oracle and audited child wiring it closes
this local lifetime finding, not all remaining service feasibility work.

Fresh local and independent recursive verification evidence is recorded under
`artifacts/airplay-worker-teardown-20261015`. No live product was restarted, no
remote was pushed, and no Gate/release/readiness verdict follows from these tests.

### Further service-worker finding (outside C1R)

The subsequent caller/lifecycle audit found the same running/joined coupling in
`lib/httpd.c`: the HTTP worker clears running at lines 626-629 before its final
logger callback, while `httpd_stop` at lines 703-719 skips join when running is
false. `raop_destroy` calls `httpd_destroy` and then `logger_destroy`, so the
service/logger can be freed while that last worker callback still owns them.
Unlike the mirror case this was source-audited, not yet barrier-reproduced.
Connection cleanup is earlier in that HTTP thread; it is not evidence that the
media-worker fix failed or that media callbacks continue after the new join.

`httpd.c` and a real HTTP self-exit/terminal-callback oracle were omitted from
the frozen C1R scope. Classify this as another `TASK_PACKAGE_DEFECT` /
`NEW_HIGH_IMPACT_FAILURE_MODE` at P31, not a P33 retry or a reason to widen the
active patch silently. Preserve the now-tested media-worker correction and keep
the factory disabled. A corrected service-lifecycle package must inspect all
remaining service workers/start failures before further production mutation,
then reproduce and fix the HTTP case. No claim of complete lifetime closure is
made by the passing C1R tests.

### C1H service-worker correction

User authorization to repair the HTTP finding is bound by
[NC-APU-00-C1H](../../.aegis/packages/NC-APU-00-C1H/package.json), anchored at
parent `87aff6a0ae6f56a652fb676499603daa57a45383` / UxPlay
`ddd7477fc880747f14022beffda0ab97889254c0`. It is a corrected P31 scope,
not an extension of the historical C1R execution package.

`httpd_stop` now joins every outstanding HTTP worker even if it already cleared
running. Service/logger destruction therefore follows the last worker callback.
Listener descriptors start invalid; listen failure closes and invalidates both
owned descriptors. A failed thread creation restores stopped/joined state,
releases the listeners and returns a negative startup result instead of success.
Normal IPv6 fallback, connection handling, authentication/nohold policy, wire
behavior and media timing are unchanged. Lifecycle calls remain serialized by an
external owner; stop/destroy from a callback is not supported.

`UxPlayHttpdTeardownTest` runs the real HTTP worker. The existing worker-deferred
callback/socket lookup API injects an accepted-socket fault in the isolated test
service, forcing actual select-error self-exit. Its final logger callback is held
while another thread destroys the service. Old code **returned too soon**; the
candidate waits for callback release and thread exit. Ordinary stop, balanced
connection cleanup, real RTSP responses, repeated stop and restart are covered.
The test owns logger/userdata until the native worker has actually exited.

`UxPlayHttpdStartFailureTest` compiles the real `httpd.c` in a test-only translation
unit, substituting only its thread-creation/listen boundaries. It does not add a
production hook or copy the state machine. Old code **reported success/running
and retained ports after creation failure**. The candidate must return failure,
retain no worker/listener, allow exclusive port rebind and successfully retry.
Both IPv4 and IPv6 listen failures are also exercised; IPv6 unavailability, if
present, is explicitly reported. Expected injected errors stay in test logs.

The native worker inventory is HTTP, audio RTP, mirror and NTP; all four stop paths
now distinguish running from outstanding join ownership. The existing platform
thread seam was not modified. Actual Windows worker tests are not proof of POSIX
runtime behavior, arbitrary concurrent lifecycle calls, or authenticated media.
The current CLI ignores existing startup error returns; C1H repairs the lower-level
API, not CLI startup reporting. The future embedded service must check these
returns rather than infer successful startup from the selected port.

Fresh local/independent recursive logs, exact source identities and limitations
are under `artifacts/airplay-httpd-teardown-20261015/result.json`. No live app was
restarted and no callback factory was enabled in the product. These lifetime
regressions do not complete same-name multi-AirPlay, Unified media, or a Gate.

## C2: explicit authenticated protocol service (local engineering)

The next slice adds opt-in concurrent RAOP admission, per-connection Digest/PIN
state and completed pair-verify identity at initial SETUP. The headless
`AirPlayProtocolService` mints logical session IDs/generations and forwards
borrowed encoded media with negotiated format and recovered ns timestamps,
without the CLI/global renderer. A bounded metadata-only probe can advertise
one receiver name. It is not enabled in the NearCast product Host/runtime.

Real loopback crypto/SETUP/RTP/mirror regressions exercise independent media,
A teardown/B progress, fresh generations, N=1/4/9/16 admission and rollback.
Synthetic payloads do not prove Apple interop or codec decode. Product shared
HID/AirPlay FIFO, private discovery-owner cleanup and Unified presentation are
not claimed by the isolated probe. See
[the service contract and hardware procedure](AIRPLAY_PROTOCOL_SERVICE.md).
Fresh local/recursive evidence belongs to
`artifacts/airplay-session-service-20261016/result.json`.

## Remaining AP-U00 work (after C2)

| Boundary | Current finding | Next required proof |
| --- | --- | --- |
| Logical sender identity | C2 exposes verified key plus opaque admitted ID/generation; claims stay untrusted | Validate physical Apple control/media connection patterns and adapter grouping without socket/IP identity |
| Concurrent admission | C2 service bypasses Legacy single-client replacement/refusal, separates transport budget and external admission | Connect the shared product capacity/FIFO/privacy owner; probe reject-new is not that policy |
| Authentication | Per-service state remains only in Legacy; C2 challenges, temporary PIN and failures are connection-scoped | Apple legacy pairing interoperability, full configured PIN/SRP/ACL matrix and product PIN policy |
| Protocol clock | C2 forwards recovered per-session NTP ns without CLI/global rebasing | Actual two-device clock/pause/flush evidence, then shared mapper integration |
| Media format | C2 preserves ct/spf/audioFormat and reported video size/codec | Capture real codec config/decoder matrix, actual dimensions/PAR/crop availability |
| Embedded service | C2 headless lifecycle/media service is separate from product wrapper | Shared Host/provider enablement, DNS-SD failure-path cleanup qualification, mutually exclusive output owner |
| Acceptance | Real synthetic authenticated loopback media is covered locally | One-name iPhone+iPad independent media and stop/flush recovery, then Unified output |

Do not count C1/C2 as completion of AP-U00, physical same-name multi-AirPlay, or
AirPlay Shared presentation. The next evidence step is coordinated two-device
protocol capture; no test service was auto-launched in the live environment.
