# NearHub Cast User-Facing Branding Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Change NearCast's user-facing product copy to NearHub Cast while preserving all compatibility identifiers.

**Architecture:** Product copy is changed at resource, runtime UI, installer, Tools Manager, and documentation boundaries. Executable names, scripts, control-plane identifiers, log paths, registry keys, and release asset names remain unchanged.

**Tech Stack:** CMake/Windows resource templates, C++, PowerShell, C# WinForms source, Markdown, existing Windows/CTest checks.

**Spec:** `docs/superpowers/specs/2026-10-31-nearhub-cast-branding-design.md`

## Global Constraints

- Every user-facing product label uses `NearHub Cast`.
- The admission toast uses `NearHub Cast joined`.
- `nearcast.exe`, scripts, protocols, logs, mutexes, registry keys, and release assets stay unchanged.
- Existing media, control, startup, and upgrade behavior stays unchanged.

## Review Focus

- Internal identifiers must not leak into user-facing labels: add/inspect focused string assertions in existing UI or tooling tests.
- Installer upgrade identity must remain stable: inspect generated WiX values and run MSI packaging rehearsal.
- Legacy Launcher and script entry points must remain unchanged: run startup contract checks.
- Existing protocol/channel behavior must remain unchanged: run CTest and boundary checks.
- Documentation and diagnostics must not introduce NearCast in visible product copy: run targeted repository search.

### Task 1: Runtime and resource branding

**Files:**
- Modify: `src/nearcast.rc.in`
- Modify: `src/main.cpp`
- Modify: `src/App.cpp`
- Modify: relevant `src/ui/*` files identified by targeted search
- Test: existing Windows UI/CTest targets and targeted search

- [ ] Replace visible product labels, window titles, CLI help headers, startup errors, and UI/Toast copy with `NearHub Cast`; use `NearHub Cast joined` for admission text.
- [ ] Preserve executable names, `nearcast-XXXX`, protocol labels, field names, and log paths.
- [ ] Run targeted source search and affected CTest target.
- [ ] Commit runtime/resource changes.

### Task 2: Installer and Tools Manager branding

**Files:**
- Modify: `scripts/Build-NearCastMsi.ps1`
- Modify: `scripts/Download-NearCastScriptTools.Gui.cs`
- Modify: relevant user-facing script usage text and documentation
- Test: script-tools self-tests and MSI packaging rehearsal

- [ ] Change visible installer/package/tool titles and copy to `NearHub Cast`.
- [ ] Keep package filenames, executable paths, resource names, registry keys, and compatibility parameters unchanged.
- [ ] Run script-tool checks and MSI rehearsal.
- [ ] Commit installer/tooling changes.

### Task 3: Documentation and verification

**Files:**
- Modify: user-facing README/docs identified by targeted search
- Test: boundary check, `git diff --check`, clean recursive checkout validation

- [ ] Update product descriptions to `NearHub Cast` and remove visible NearCast product references.
- [ ] Confirm remaining NearCast/nearcast references are internal compatibility identifiers.
- [ ] Run required Windows target/test, boundary check, formatting check, and clean recursive checkout validation.
- [ ] Commit final documentation and verification updates.
