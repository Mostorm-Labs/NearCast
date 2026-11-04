# Receiver Touchback Mode Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add the requested upper-left receiver switch and safe native touch ownership.

**Architecture:** Product-owned input state gates existing per-peer binary Batch forwarding. WebView renders a confirmed-state button; native hit regions keep it reachable above video and separate local chrome from pictures.

**Tech Stack:** C++17, Win32 pointer input, WebView2, existing WebCast DataChannel.

**Spec:** `docs/superpowers/specs/2026-11-02-receiver-touchback-mode-design.md`

## Global Constraints

- Default off; WebCast only; no wire or dependency changes.
- Preserve uncommitted runtime preflight fixes.
- Work here in `codex/touchback-webcast`; sender changes belong to the authorized sender chat.

## Review Focus

- A Move/Up without Down must never start another contact or switch targets.
- Rebinding or resizing during a contact must cancel the old target.
- Chrome and source popups must not steal active picture gestures.
- Fade/fullscreen must leave the exit button reachable.
- Queue pressure and deactivation must release contacts without stuck input.

### Task 1: Input mode state and routing

- [ ] Add failing model tests for default-off, WebCast/AirPlay isolation, contact pinning, cancellation, geometry/rebinding and overload.
- [ ] Build/run `PresentationControlsTest`, observe failure, implement `PresentationTouchbackInput` and rerun.

### Task 2: Native host and visible entry

- [ ] Extend real WebView tests for confirmed button state and toggle messages; observe failure.
- [ ] Connect native state, switch hit region, pointer handling, Escape and visibility/capture cancellation; suppress picture navigation and source popups only while enabled.
- [ ] Add isolated native host fixture verifying hit ownership, touch forwarding, mouse/local UI exclusion and mode exit; run affected Windows tests.

### Task 3: Validate and deploy

- [ ] Build receiver, run affected tests, boundary and diff checks, and recursive-checkout verification.
- [ ] Coordinate sender cancellation/readiness; deploy the built receiver and explain both opt-ins.

Execution ruling: this is completion of the already approved receiver opt-in, not a new transport design. Implement inline as the user requested. Leave changes reviewable in this existing worktree.
