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

- [ ] Write tests for TXT sanitization, service capabilities, request parsing and bounded rate limiting.
- [ ] Implement pure policy helpers and callback result mapping.
- [ ] Run the focused CTest target and commit.

### Task 2: Local backend publisher and endpoint

**Files:** Modify `src/webcast/LocalWebCastBackend.h/.cpp`, `src/webcast/WebCastUnifiedHost.*`, `src/casting/UnifiedCastHost.cpp`; add publisher tests.

- [ ] Add DNS-SD registration for the single NearCast service using the existing SDK.
- [ ] Add `/nearcast/code-display` and connect accepted requests to `RaiseWindow`.
- [ ] Ensure stop unregisters services and no code is returned.
- [ ] Run focused WebCast tests and commit.

### Task 3: Sender capability handling and integration

**Files:** Modify the Tauri sender discovery/request modules in `NearCast-Desktop-TX` and notify the sender session.

- [ ] Require `code-display-v1` before issuing the request.
- [ ] Display result status and preserve manual code entry.
- [ ] Run all sender Node/Rust tests.

### Task 4: Verification and device test

- [ ] Run affected Windows targets/tests, AXTP boundary check, `git diff --check`, and clean recursive checkout validation.
- [ ] Run LAN discovery, code-display, manual pairing, and AirPlay exclusion on the local machine when both binaries are available.
