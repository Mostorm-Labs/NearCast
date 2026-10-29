# NC-WC-S01

Baseline 57ba35481d9fccf90d0b1b24267072260f5b999e preserves validated mixed
HID/AirPlay, layout/audio controls, HID readmission and UI withdrawal work.
Do not alter the actual branch or index. NearHubLauncher 33febad contains
the cloud room protocol and browser PeerConnection. The downloaded API and
sequence diagram confirm data-only initial negotiation, DataChannel media
renegotiation, rotating codes, token restoration and server-authoritative leave.

This slice replaces only receiver signaling ownership: serial pure state emits
typed effects; native WinHTTP owns socket handles and cancellation. The consumer
must dispatch effects outside locks and fence callbacks by socket epoch and
peer generation. No source acquires a presentation slot merely by joining.
The future WebRTC/provider slice commits MediaReady through shared admission.
Use a bounded ingress budget distinct from visible capacity so cloud room FIFO
does not preempt a healthy presentation while a new peer is still negotiating.

Tests first: created/joined must retain receiver identity; old socket and old
peer callbacks cannot affect replacements. A transport fixture exercises real
Windows upgrade/fragmentation/cancellation, not mocked send-call counts.
Default cloud TLS remains verified. Insecure transport is test-only, explicitly
restricted to numeric loopback. Never echo payloads or credentials in errors.
