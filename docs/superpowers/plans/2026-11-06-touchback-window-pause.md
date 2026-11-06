# RX window pause implementation plan

> **For agentic workers:** Use superpowers:executing-plans for inline execution. The user explicitly requests automatic recovery and the existing validation branch.

**Goal:** Window changes pause Touch capture without revoking consent/request or closing a healthy R2 input context.

**Architecture:** Separate retained per-target authorization from native window availability. Pause cancels contacts once; restore fences old pointer history and accepts fresh Down. The product owner keeps the context and forwards terminal samples while paused. Existing state fields express active context with ineffective capture and `INPUT_WINDOW_INACTIVE`; both UI surfaces display Paused.

**Tech Stack:** C++17, Win32/WebView2, existing R2/Axent contracts, shared JS view.

**Spec / confirmed requirements:** User requests that enabling RX control survives minimization and restoration without manual re-enabling. This is a scoped correction of window lifecycle policy; no new wire fields, dependencies, or input types. Explicit Off/Esc, target retirement, native errors and connection failure remain fail-closed.

Baseline: `9dec3b27302d6d8a08da3fab484e8e9a920bc015`, existing `codex/touchback-rx-joint-debug` worktree. Keep all R2 gitlinks/generated artifacts unchanged.

### Task 1: Correct temporary window pause without changing R2

- [x] Add failing model, real native window, projection and shared view regressions for retained authorization, one Cancel, fresh-down recovery and truthful pause.
- [x] Separate model/host availability, fence resume timestamps, retain owner gates/context and forward pause terminal samples. Add real Host/AXTP/WebRTC coverage for pause, cancel, no reopen, opening while minimized and explicit Off while paused.
- [x] Run affected tests and full CTest, Node view checks, boundary and clean recursive checkout verification; review once, address significant findings, build/restart only this test RX and save commit/hash/evidence.
