# NearCast WebCast mDNS and code-display Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Publish NearCast WebCast receivers over mDNS and let a selected LAN sender request a local display of the existing four-digit pairing code without disclosing it.

**Architecture:** NearCast's local HTTPS WebCast backend owns a DNS-SD lease and a bounded JSON control endpoint. A small product-owned policy validates requests and invokes the existing presentation UI; Tauri consumes the published capability and keeps code entry as a separate, on-site authorization step.

**Tech Stack:** C++17, IXWebSocket/OpenSSL, Apple Bonjour DNS-SD SDK already used by AirPlay, nlohmann::json, CTest; Tauri sender uses Rust mdns-sd and JavaScript discovery modules.

**Spec:** `docs/superpowers/specs/2026-10-30-nearcast-webcast-mdns-code-display-design.md`

## Global Constraints

- Never publish or return pairCode, roomCode, token, password, or secret.
- Publish only `_nearcast._tcp`; advertise WebCast, code-display, and touchback as capabilities of the NearCast service.
- Keep the existing four-digit on-site pairing flow and AirPlay behavior unchanged.
- Use the existing Bonjour dependency; do not add a new third-party runtime.
- Keep product policy in NearCast and respect `docs/architecture/LAYER_BOUNDARIES.md`.

## Review Focus

- Malformed or oversized code-display requests are rejected before UI actions.
- Rate limiting cannot be bypassed by changing requestId and does not leak the code.
- mDNS TXT output cannot contain sensitive keys.
- Start/stop and network changes do not leave stale DNS-SD registrations.
- A NearCast service with missing or unknown capability tokens is treated as unsupported for the corresponding action.

### Task 1: Request policy and DNS-SD TXT contracts

**Files:** Create `src/webcast/LocalWebCastDiscovery.h/.cpp`, test `tests/local_webcast_discovery_test.cpp`; modify `CMakeLists.txt`.

- [x] Write tests for TXT sanitization, service capabilities, request parsing and bounded rate limiting.
- [x] Implement pure policy helpers and callback result mapping.
- [x] Run the focused CTest target; initial implementation committed in d23c63a.

### Task 2: Local backend publisher and endpoint

**Files:** Modify `src/webcast/LocalWebCastBackend.h/.cpp`, `src/webcast/WebCastUnifiedHost.*`, `src/casting/UnifiedCastHost.cpp`; add publisher tests.

- [x] Add DNS-SD registration for the single NearCast service using the existing SDK.
- [x] Add `/nearcast/code-display` and connect accepted requests through the product owner to a separate 15-second `ShowWebCastCode` prompt.
- [x] Ensure stop unregisters services and no code is returned.
- [x] Run focused WebCast tests; final corrections are recorded in this branch.

### Task 3: Sender capability handling and integration

**Files:** Modify the Tauri sender discovery/request modules in `NearCast-Desktop-TX` and notify the sender session.

- [x] Require `code-display-v1` before issuing the request (sender session implementation).
- [x] Display result status and preserve manual code entry (sender session implementation).
- [x] Run sender Node/Rust tests (sender reports 44 JS + 2 Rust passes; later address/lease corrections still in progress).

### Task 4: Verification and device test

- [x] Run affected Windows targets/tests, AXTP boundary check, `git diff --check`, and clean recursive checkout validation (76bc619; independent Release build and 9/9 tests).
- [ ] Run LAN discovery, code-display, manual pairing, and AirPlay exclusion on the local machine when both binaries are available.

Evidence and remaining product limits are tracked in `docs/verification/WEBCAST_DISCOVERY_LOCAL_20261030.md`. The real Bonjour/HTTPS and native product owner/UI tests use synthetic codes and generated media; they are not physical sender acceptance. Sender TLS trust, multi-interface address selection and discovery renewal require coordinated end-to-end verification.
