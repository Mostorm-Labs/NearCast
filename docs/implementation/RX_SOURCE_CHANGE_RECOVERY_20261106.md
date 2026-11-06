# RX input source-change recovery

2026-11-06, Windows x64, `codex/touchback-rx-joint-debug`.

## Report and scope

The user reported that resizing the shared application window left Touchback
unable to recover through Enable. The user confirmed application-window capture.
The paired R2 TX currently proves only full-monitor capture at native resolution;
application-window capture remains unsupported. This fix does not bypass that
proof or add window-to-desktop coordinate mapping.

An independent RX lifecycle defect was reproduced: valid source advertisements
changing geometry, availability, source binding or accepted capabilities called
`WebCastInputPeer::Fail`, closed the input DC, and stranded the old input context
instead of retaining a control path for confirmed cleanup.

## Change

- Fence new samples immediately when the current source becomes invalid.
- Keep the authenticated control session and old stream ID for native cleanup.
- Stage the latest advertisement while open/close is pending. A late successful
  open for the retired source is usable only for cleanup, never capture.
- Apply the latest source after confirmed close; explicit Enable can prepare a
  new, non-reused stream on the existing DC and media peer.
- Failed cleanup remains blocked and retryable. Malformed contracts still fault
  the session. Existing product consent and gate ownership remain unchanged.

No AXTP fields, IDs, generated inputs, submodule pins or TX code changed. The
contract remains `0.18.0-dev.feac6fa2a4b9`, unpublished.

## Verification

The new peer regression first failed on the previous implementation. Its six
scenarios cover geometry revision, reduced contact limits, unavailable capture,
replacement source ID, failed close followed by explicit retry, and source
replacement during a pending open. They require confirmed cleanup and verify a
fresh two-contact lifecycle on a new stream without retiring the session.

The real Host/WebRTC regression holds a contact through source invalidation,
observes release and retained consent, checks the unavailable-geometry reason,
then verifies Enable recovery and fresh gestures after a valid source returns.
It also verifies geometry-only replacement on the same control channel. These
owned-window fixture tests do not establish physical TX application delivery.

The complete Windows build and CTest suite passed: **102/102**, 545.77 seconds.
All six control-console Node test groups and the AXTP dependency boundary check
passed. Independent review found no actionable issues.

Build, test and boundary logs are stored in the local evidence directory
`NearCast-TX-RX/results/rx-source-resize-20261106` outside the source checkout.
For physical retesting, select the entire primary display at its original
resolution in the TX system picker; resize an application within that display.
