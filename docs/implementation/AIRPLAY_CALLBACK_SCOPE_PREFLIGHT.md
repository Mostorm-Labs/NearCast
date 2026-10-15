# AirPlay callback ownership preflight

Date: 2026-10-15. Slice: NC-APU-00-C1 within the
[AirPlay Unified plan](AIRPLAY_UNIFIED_PRESENTATION_IMPLEMENTATION_PLAN.md).
Status: **BLOCKED by a worker-teardown safety finding; do not enable the factory
in the product.** The local callback work is preserved, not qualified complete.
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
  -> existing protocol child stop/destroy APIs called (see safety blocker below)
  -> final connection flush returns
  -> factory release (unsafe if an old worker still has a final callback)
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

## Blocking worker-teardown finding

The source audit found a gap in the existing child-stop APIs, not a reproduced
crash in the live product. In `lib/raop_rtp_mirror.c`, the worker sets `running`
false before invoking its final `conn_reset` / unsupported-codec callbacks.
`raop_rtp_mirror_stop` returns early when `running` is false even if `joined` is
still false, and `destroy` then frees the worker. Consequently, returning from
the old destroy API does not establish callback quiescence. Releasing newly
owned userdata immediately afterwards could race that final callback.

Audio RTP and NTP stop paths also couple the running/joined checks and require
review before making the broader ownership guarantee. Unsupported-codec handling
currently calls mirror stop from its own worker; merely removing `!running` from
the early-return guard could introduce self-join. That is not a safe one-line fix.

The loopback test starts no media workers and therefore cannot detect this race.
Passing it, or full CTest, must not be reported as satisfying child-thread lifetime
safety. The frozen C1 package omitted the needed worker files and active-worker
oracle. This is a `TASK_PACKAGE_DEFECT` / `NEW_HIGH_IMPACT_FAILURE_MODE`, requiring
P31 scope/oracle correction before further production mutation, not a silent
extension of C1 or a claim that AP-U00 is done.

Required continuation: include `raop_rtp_mirror.c`, `raop_rtp.c`, `raop_ntp.c` and
the platform thread seam as needed; add a real-worker/barrier regression that
holds the final callback while another thread requests destruction. Prove that
destruction/release waits until the callback returns, including self-exit and
unsupported-codec cases, without self-join. Preserve the current callback scope
work and keep the factory out of the product until that proof succeeds.

## Remaining AP-U00 work

| Boundary | Current finding | Next required proof |
| --- | --- | --- |
| Logical sender identity | A TCP connection is not a sender or presentation session | Bind authenticated protocol identity/session generation; group control/media connections without relying on an IP or socket |
| Concurrent admission | `-nohold` still replaces the old RAOP client; without it the core rejects a second RAOP client | Explicit service mode with bounded candidates and product-coordinated admission; preserve Legacy behavior |
| Authentication | Pairing session and FairPlay object are per connection, but nonce/random password/failure count and PIN state still include service-global state | Independent challenges and authentication outcomes with shared product PIN policy; test one sender failing while the other continues |
| Protocol clock | RTP/NTP objects are separate; `uxplay.cpp` still owns global offset/session clock state | Per-logical-session recovered media time with declared units and discontinuities, before the shared mapper |
| Media format | Audio may be LPCM/ALAC/AAC-LC/AAC-ELD; video exposes source/display sizes | Capture negotiated config/codec data and actual dimensions; freeze the normalized adapter contract |
| Embedded service | The existing wrapper still invokes the CLI main and native renderers | Explicit service lifecycle and owned media callbacks, mutually exclusive with Legacy output |
| Acceptance | Only transport callback ownership is implemented here | Same-name two physical AirPlay senders with independent authenticated media and stop/flush recovery, then Unified output |

Do not count C1 as completion of AP-U00, same-name multi-AirPlay, or AirPlay Shared
presentation. The next implementation slice should address sender/admission and
authentication isolation before enabling the new service in the product.
