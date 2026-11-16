# Native TX signaling selection

The native sender defaults to LAN-only signaling. Disabling its LAN setting
selects cloud signaling for the next connection. There is no automatic fallback
between these modes and no migration of established peers. The selected route
does not change media admission, input consent, stop/share or privacy policy.

RX keeps one local listener and a local room ready while cloud is healthy.
Both use the existing product media owner; local peers have independent room,
code, token and generation. The local receiver clears its public STUN setting;
TX uses `iceServers: []`. ICE checks, DTLS/SRTP and SCTP continue directly.
This does not bypass LAN client isolation, routing or UDP firewall restrictions.

## Discovery hints

The single `_nearcast._tcp.local.` identity adds capabilities
`signaling-select-v1,code-display-v2` and these bounded TXT strings:

| Key | Meaning |
| --- | --- |
| `runtime` | RX runtimeInstanceId, changed on process restart |
| `status-rev` | Decimal revision of readiness hints |
| `local-state` | ready only when a local room has a usable current code |
| `cloud-state` | ready only when the cloud room has a usable current code |

States are ready/unavailable. Listener presence alone is not room readiness.
DNSServiceUpdateRecord updates readiness without removing the device. Broadcasts
are cached hints, not identity/admission authority. No pairing code, token or
private key is advertised. SRV and A/AAAA determine the destination; TXT cannot
redirect native traffic to arbitrary URLs.

## Explicit code display

`POST /nearcast/code-display`, after saved SPKI verification, accepts v2:

```json
{"type":"nearcast.code_display.request","version":2,"deviceId":"board",
 "requestId":"request-1","reason":"sender-device-selected",
 "backend":"local","runtimeInstanceId":"current-rx-runtime"}
```

Backend is exactly local/cloud. The owner rechecks the process identity and
chosen room's current code. It displays that backend's code for 15 seconds,
without changing the global backend, other peers or media window visibility.
Code rotation/revocation withdraws the old prompt. AirPlay auth keeps precedence.
The visible top strip uses the requested backend during the prompt lease.
Legacy v1 display also pins its current backend label and code for that lease;
a default cloud-to-local switch withdraws the old prompt until a fresh request.

The v2 acknowledgement contains type/version/requestId/status plus deviceId,
backend and runtimeInstanceId; it never contains the code. TX requires all
correlation fields to match before enabling that route. Codes remain entered
by the user. Old receivers are usable with cloud mode; LAN mode reports missing
support rather than silently connecting to cloud.

## Native WSS

TX's shared Rust owner resolves the selected live DNS-SD record again, requires
local readiness and the same runtime, and uses the saved SPKI pin for WSS.
The sender upgrade carries `role=sender&runtime=<id>`; RX rejects a stale runtime.
The Origin is the resolved local HTTPS authority. HTTP header names are parsed
case-insensitively, duplicate known fields remain invalid, foreign origins and
untrusted receiver-role connections remain rejected.

The IPC adapter only carries bounded text signaling, with per-connection IDs,
ordered outbound calls, bounded native queues, cancellation, trust revocation
and shutdown cleanup. Media/typed input remain in the existing browser WebRTC
peer and authenticated DataChannels. No system certificate store changes or
browser TLS bypass are used. Shared code targets Windows and macOS; macOS
builds and real network/capture permissions require macOS verification.

Validation includes real Bonjour TXT updates, backend-specific HTTPS requests,
current-runtime fencing, real TX Rust WSS against an isolated RX C++ listener,
cloud/local coexistence, browser LAN route without cloud WebSocket creation,
and the existing stop/input regression suites. Synthetic/loopback tests do not
replace physical LAN audio/video acceptance.
