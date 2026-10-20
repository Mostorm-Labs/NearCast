# NC-HID-R01

The 14:55 hardware trace records a successful HID view, then retirement and
transport closure with NA20 continuously online. The old host suppresses all
reacquisition until receiver online_generation advances, so NT10-only replug
cannot reach the product. The approved change is sender-source readmission,
not unconditional poll-based reacquisition.

Preserve the validated c94c26fb10e62018636fb92b1ba09182d19dfa59 baseline and
all existing native work. Use only public Axent typed stream lifecycle. The
mixed owner opts into parking: close the semantic presentation immediately,
drop parked frames, keep bounded source observation. Require a current video
SourceRecovery close and fresh reopen; create a new presentation generation,
re-prime normally, and never replay old audio/video or stale UI actions.
Receiver removal and shutdown still release the actual Axent lease. Direct
standalone providers retain their existing release-on-retire default.

First action: execute RED under a continuously online receiver with a real
AxentHost lifecycle, not receiver offline/online fixtures. Verify isolation,
stale events, source-id reuse and repeated cycles before full/recursive tests.
