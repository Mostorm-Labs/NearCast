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
