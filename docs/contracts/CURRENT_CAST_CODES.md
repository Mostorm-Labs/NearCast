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

AirPlay returns live `challenges`, each containing decimal uint64 string
`attemptId`, `challengeId`, `displayRequestId` and optional `pinCode`. Query an
exact attempt using `attemptId`. A top-level `pinCode` is returned only when
there is exactly one matching live challenge. With multiple requests, use the
array or a selector instead of guessing whose code is current. With none,
`hasPinCode` is false. This never predicts a future randomly generated password.
The floating prompt's display timeout and credential validity are independent.

## Events and recovery

Subscribe to `cast.pinCodeChanged` (or `cast.*`). Inspect `data.config.protocol`
to select the owner. WebCast rotation, loss/restoration and backend changes
publish the current code state, including `hasPinCode: false` on loss. AirPlay
creation/redisplay/retirement publishes changes with the affected `challenge`
identity; each password display occurrence also publishes `cast.pinCodeRequired`
with the code and exact `config`. Withdrawal contains no retired plaintext.
Events can carry secret material and mark `redactionRequired: true`.

Query again on connection/reconnection and after a notification. An event is not
a durable history or a guarantee that its credential is still valid when read.
Queries execute on the same owner lane as backend selection; they never alter
the receiver, refresh/rotate a code, reconnect a sender or replay authentication.

The debugger's **Current pairing codes** panel queries both protocols, refreshes
on PIN notifications, clears on disconnect/failure and ignores superseded query
responses. Explicit code display exists only in memory. Traffic, inspector,
copy/export logs redact credential values recursively. Raw manual requests keep
their exact outgoing text; only their diagnostic copy is redacted if necessary.
