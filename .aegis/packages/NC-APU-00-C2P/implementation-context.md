# Password-protected same-name protocol verification

Baseline 24b0ef8 / UxPlay e861745. C2 is completed local engineering and remains
hardware-pending. Do not reopen its frozen package. Existing main CLI already
uses bare --airplay-password for random four-digit passwords; its Host remains
separate from this new service. New service currently has no passwd/display
callbacks and advertises pw=false. Native concurrent auth is per-connection but
full media teardown does not clear authenticated, allowing same-TCP reuse.

Prepare/commit/abort: keep auth candidate/challenge handles separate from the
logical session; expose a scoped code to the bounded observer before 401;
bind the successful challenge to the session only after authenticated admission.
End/release clears the challenge display, and full random-mode media teardown
clears authorization. All secret-file I/O belongs to the probe main thread.
Defaults and Legacy stay unchanged; no graph or file waits in native callbacks.

First action: real socket RED for same-TCP full teardown authentication reuse;
then service RED for missing auth callback wiring. Preserve existing C2 protocol
tests and the live PID 223736 (verify path/birth, not PID alone). P1 maps to
native teardown/service auth; P2 to observer/probe; P3 to build/boundary/recursive
validation. Unresolved semantic decisions: none. Independent random draws may
coincidentally have the same four digits; fresh challenge/nonces, not a global
unique-code promise. This is local engineering, not Gate review authority.
