# Current AirPlay / WebCast codes

The Unified receiver implements the existing `cast.getPinCodeConfig`,
`cast.pinCodeChanged` and `cast.pinCodeRequired` routes. Codes are separate from
the public multi-source and backend snapshots. This is an unpublished local
contract correction, not a published AXTP release.

## Query

```json
{"method":"cast.getPinCodeConfig","params":{"protocol":"webcast","includeSecret":true}}
```

Use `protocol: "airplay"` for AirPlay. An omitted protocol preserves the old
AirPlay default. `includeSensitive: true` remains an alias of `includeSecret`;
either requests plaintext. Without either flag, only metadata is returned.
Legacy `cast.getStatus` with `includeSensitive: true` restores its AirPlay
`pinCode` section. Queries containing `controlVersion` or the new sections
continue to use the public secret-free snapshot contract.

WebCast returns `protocol`, `backend` (`cloud`, `local`, `none`), `enabled`,
`hasPinCode` and, when requested and available, `pinCode`. This is the backend
selected for new joins, even if existing media peers remain on another backend.
Ready signaling without a refreshed code must not reuse the previous code.
The query also returns `backends.cloud` and `backends.local` with independent
`hasPinCode` values. Each entry includes `pinCode` when its current code is
available and the request explicitly asks for plaintext.

AirPlay default `scope: "access"` returns the prepared code for new joins before
any request exists. `codeGeneration` is a decimal uint64 string; repeated digits
do not mean the generation stayed the same. Startup prepares the first code.
An exact authenticated source's committed media presentation rotates it once.
Authentication, mere connection, failed admission, duplicate owner polls, FLUSH
and UI redisplay do not rotate it. Other protocols do not rotate AirPlay codes.

Already waiting requests freeze their original code, generation and expiry;
another source's successful presentation never changes them in place. Both the
initial SRP pairing PIN and verified-device RTSP password use the prepared code.
Their native proof/nonce and per-request lifetime remain independent. Five-failed
Digest challenge replacement remains scoped to that request. Rotation failure
withdraws future access rather than substituting a fixed fallback password.

The `challenges` array carries active `attemptId`, `challengeId`, `displayRequestId`,
`codeGeneration` and optional plaintext. Query `attemptId` for `scope: "challenge"`:
the bound code may differ from the current access code. A retired request reports
`hasPinCode: false`; it does not clear the independently available access code.
The floating prompt's display lease remains independent of credential validity.

## Events and recovery

Subscribe to `cast.pinCodeChanged` and `cast.pinCodeRequired` (or `cast.*`). Inspect `data.config.protocol`
to select the owner. WebCast rotation, loss/restoration and backend changes
publish a notification for either backend. Query the current cloud and local
codes after a notification. AirPlay creation/redisplay/retirement publishes
changes with the affected `challenge`
identity; each password display occurrence also publishes `cast.pinCodeRequired`
with the code and exact `config`. Withdrawal contains no retired plaintext.
Events can carry secret material and mark `redactionRequired: true`.

When a WebCast code display request successfully shows a receiver prompt,
`cast.pinCodeRequired` carries `data.config.protocol = "webcast"`,
`data.config.backend = "local"` or `"cloud"`, and the exact `data.pinCode`
displayed by the receiver. For version 2 HTTPS requests, RX adds `requestId`
as an optional product extension. Launcher uses this event's code for the display
request, even when its requested backend differs from the default for new joins.
The HTTPS acknowledgement contains status and identifiers only.

Query again on connection/reconnection and after a notification. An event is not
a durable history or a guarantee that its credential is still valid when read.
Queries execute on the same owner lane as backend selection; they never alter
the receiver, refresh/rotate a code, reconnect a sender or replay authentication.

The debugger's **Pairing codes** panel shows AirPlay, WebCast Cloud and WebCast
Local. It refreshes on PIN notifications, clears on disconnect/failure and
ignores superseded query responses. Explicit code display exists only in memory. Traffic, inspector,
copy/export logs redact credential values recursively. Raw manual requests keep
their exact outgoing text; only their diagnostic copy is redacted if necessary.
An explicit `includeSecret` / `includeSensitive` Method+Params query also opens
an in-memory result directly beneath the Protocol Lab editor. This result shows
the requested code and distinguishes prepared access from bound challenges.
Its value updates on notifications and is cleared on disconnect or invalidation.
The ordinary Traffic JSON remains redacted; `[redacted]` there is a debugger
diagnostic copy, not evidence that a successful receiver query omitted its code.
