# RX automatic recovery after source geometry changes

2026-11-06. Existing branch `codex/touchback-rx-joint-debug`, baseline `d842081`.
Paired TX work starts at user-selected `e413389c3d83f7a2958be75f95e735053fde4419`
on `codex/window-resize-touchback-recovery`.

RX previously retained the input channel after a valid source change but cleared
controllerRequested, requiring another Enable. Recovery now retains the user's
intent only for temporary geometry/readiness changes. Old samples are fenced,
the old native owner must confirm close, and the latest valid source opens a
fresh stream. New native Down events are required after recovery.

The recovery marker survives confirmed close until a new active open. Explicit
Off, permission withdrawal, transport loss and target retirement cancel it. A
private synchronous source observation prevents a queued valid descriptor from
hiding an intervening denial. This callback is not an AXTP method or wire event.
Late open success is cleaned up; late rejection can retry only without pending
native cleanup. Cleanup failure still blocks new ownership and requires explicit
release retry.

The shared RX/control-console view now explains sender foreground loss,
minimization and pending geometry as pauses. Generic geometry failure no longer
incorrectly requires full-monitor capture for a TX with native window support.

The new native Host regression failed before the fix when temporary source loss
cleared intent. Its expanded cases use real UI consent, real WebRTC and an
independent R2 endpoint. They cover held contacts, successful/rejected late
prepares, denial plus restoration in one event batch, Off during recovery,
Escape and transport loss. A fresh owned Host isolates channel-loss consent
from the UI state intentionally dismissed by Escape.

The AXTP/R2 snapshot and all submodule pins are unchanged. Final Windows build,
full-suite, boundary and clean-recursive-checkout results are recorded in
`NearCast-TX-RX/results/window-resize-recovery-e413389/manifest.json`. Automated
fixture injection is not physical two-machine acceptance.

## Stop sharing and select another screen

The user confirmed their monitor switch uses TX Stop sharing, then Start
sharing and a new screen selection. TX keeps the same peer/DataChannel and
reuses its media sender with `replaceTrack(null)` followed by a new track.
Unlike an in-place geometry update, this advertises `CAPTURE_UNAVAILABLE`.
RX treated that reason as permanent revocation and cleared controllerRequested.

That absence is now resumable within the existing transport and complete
presentation target. The old stream and held contacts still require confirmed
release. No input opens while the source is absent; a freshly validated source
opens a new stream without another Enable. Explicit Off during the pause,
permission denial, transport loss and target retirement retain their existing
cancel behavior. The shared receiver/console view labels this state Paused and
explains automatic recovery after screen selection.

`UnifiedTouchbackMonitorSwitchTest` uses the real product Host, real local UI
consent, WebRTC/H.264, an independent R2 endpoint and owned synthetic Touch.
It pauses RTP video for 1.5 seconds with an unavailable source, confirms held
contact release, then renegotiates with a fresh source/geometry and real video
sizes 160x90 -> 320x200 -> 160x90. Each replacement requires a fresh stream and
new Down/Up, and explicit Off while stopped must survive the next share. The
source-stop intent assertion fails on the original production policy. The
fixture pumps its own foreground window queue so native Touch release does
not time out while the product UI runs on a separate thread.

The paired TX Edge browser test separately exercises actual track replacement
and media restart. RX's RTP valve preserves its existing track and audio, so
these are complementary automated checks, not a claim of physical dual-monitor
or two-machine acceptance. Evidence is recorded under
`NearCast-TX-RX/results/monitor-switch-20261106`.
