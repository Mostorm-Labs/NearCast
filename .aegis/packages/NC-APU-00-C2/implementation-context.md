# C2 design preflight / local engineering

Anchor: NearCast e9f30dc / UxPlay bfe4fd7. C1/C1R/C1H remain frozen and retained.

Current: one service callback table by default; optional transport factories; CSeq admission still replaces/refuses a peer; Digest nonce/random PIN/failure count remain global. Pairing-session crypto, RTP and NTP already live on each connection. Legacy HLS can stop the first RAOP peer. No product factory enablement exists.

Target: an explicit pre-init opt-in requires a factory with session begin/end hooks, requires completed pair-verify before first crypto SETUP, and rejects HLS rather than touching a peer. Each transport owns its authentication challenges and PIN snapshot. Service-wide receiver key/config/discovery remain shared. Claimed device fields are metadata, not the identity proof. A verified public key is exposed only after signature verification. A logical session/generation is minted by the service only when the admission owner accepts; never use socket/IP as that identity.

Prepare/commit/abort: validate SETUP key lengths, pair verification and FairPlay prerequisites before reserving. External begin callback reserves synchronously without graph waits. Publish session before its workers start; rollback children and issue end on any initialization failure. Repeated initial SETUP on a live session returns conflict instead of losing children. Full teardown/connection close joins children, flushes, then issues exactly one end; callback scope release is last. Partial track teardown/flush never stops another session. Stop/destroy externally serialized and forbidden from callbacks.

The NearCast service owns contexts and relays borrowed frames, format, recovered local/remote NTP nanoseconds and lifecycle; no renderer, timestamp rebase, decode or product policy. Callback consumers must be bounded/nonblocking/no-throw, copy before returning, and treat session/generation as cancellation keys. Frame pointers and metadata in native callbacks are borrowed. The probe only counts/records metadata, does not record content or play sound. Its full-capacity policy is explicitly reject-new, not product FIFO.

Probe capacity presets 1/4/9/16 use a separate transport budget 3*N+4 (maximum 52, below Windows select socket capacity). Automated tests do not register Bonjour. A manual probe registers one AirPlay+RAOP receiver identity with legacy pairing advertised; HLS/AirPlay2 buffered audio unsupported. Actual Apple compatibility remains hardware-pending. Existing live NearCast and paused heartbeat are unchanged. No production runtime wiring or new product defaults.

RED precedes production mutation. Local full suite, boundary and parent/child diff checks plus independent recursive checkout of the exact candidate are mandatory before parent submission. Existing artifacts are not deleted. No remote materialization or P34 claim.
