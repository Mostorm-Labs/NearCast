# C2R pairing-advertisement compatibility repair

User approved the next repair after the C2D1 handset trace. This is a new
local engineering slice; the completed diagnostic package is not expanded.
Repository: github.com/Mostorm-Labs/NearCast. Parent baseline:
f703f535d258b38b43f731adce0cca4209da0d14; native UxPlay remains
d1b8f09166e801ab63f419b129a4a273d1ec89bf.

Observed handset connection: fp-setup 200 twice, then SETUP 470 without
pair-verify; password generation was not reached. Current random discovery
clears feature 27 to match bare single-client UxPlay -pw, whereas the session
service mandates a verified peer. UxPlay's raop_handlers.h documents that
clearing this bit omits pairing and its per-client ECDH secret. The narrow
hypothesis is this advertised capability contradicts the multi-session gate.

Keep mode 3/pw=false and the native verified-peer, Digest, FairPlay, capacity,
per-peer code ownership, fixed expiry, reconnect and nonce checks unchanged.
Advertise implemented legacy pairing in both password/no-password modes.
The real-process regression must select pair-verify only when the captured
TXT and /info capability advertise it, then reach a private code/401 and
authenticate using that code. Without the repair it must fail at 470.
Keep explicit unverified-SETUP rejection and all existing isolation tests.

No native change, raw debug, SDK, default, media, Axent, remote push, release
or unrelated process changes. After full checks/local commit, start one fresh
600-second protocol-only receiver, not playback, after the old probe exits.
Physical Apple behavior is corroborative, not proved by a synthetic peer.

ImplementationDesignPreflight: source owner is AirPlayProtocolService::start;
DNS-SD and /info consume the same discovery object; no ownership, lifetime,
admission or secret publication boundary changes. Private files remain private.
unresolved_semantic_decisions: []
authority_conflict: false
verification_conflict: false
package_scope_conflict: false
