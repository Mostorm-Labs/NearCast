# C2D1 sanitized AirPlay control-path observation

## User authorization

The user approved: "补脱敏的连接、请求和状态码诊断，再让 iPhone 连接一次；不直接放宽认证。继续进行下一步把".
This is a new diagnostic slice, not another password or pairing fix.

## Frozen scope and design preflight

Trusted parent: 99935adf3825ef6cbb30d03961f288e07a5f62c8.
Trusted native UxPlay: bf62df0506b794449b365bc90027851a55833416.
The last physical run produced a phone prompt but no password callback.
The isolated request matrix proved 501 before dispatch and 470 before code
generation, not which path the phone actually took. ERR-level logs omit the
needed connection/request milestones. Raw DEBUG logging can disclose secrets.

Add an optional typed native callback carrying only enum classes, sequence
number, status and boolean auth state. Emit open/close and parsed request/
completed response milestones, including early rejection. Native never sends
raw strings, headers, bodies, addresses, key material or password data through
this seam. The callback cannot change a response or admission decision.

NearCast mints an opaque connection ID separate from logical media identity,
copies the fixed metadata, and exposes it only when explicitly enabled by the
headless diagnostic probe. Normal service configuration defaults off. The
probe uses its existing bounded event queue/overflow reporting and 250ms main
thread output, not file I/O on native workers. Remove raw public peer-key hex
from probe diagnostic samples; identity remains in the service contract.

Tests exercise real sockets and the actual probe, with the existing test-only
LAN-publication boundary. First RED: real GET /info succeeds but no request/
response metadata appears. Then test 501/470/401, auth-state transitions,
reconnect IDs, default-off and secret canaries. Preserve wire/auth behavior.
Run full Windows tests, repeats, boundary/diff and exact clean recursive
validation before the bounded physical launch. Commit locally only.

unresolved_semantic_decisions: []
authority_conflict: false
verification_conflict: false
package_scope_conflict: false
