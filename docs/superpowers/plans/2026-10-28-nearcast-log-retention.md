# NearCast Log Retention Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Prevent unbounded NearCast log accumulation by performing one safe cleanup pass at startup and retaining logs within the approved 7-day, 100-file, 100 MiB defaults.

**Architecture:** Keep the existing 10 MiB runtime segment rotation. Before opening a new process log, enumerate only known `nearcast-*.log` files in the same log directories, identify files belonging to live NearCast processes, and remove only safe historical files until age, count, and byte limits are met. Cleanup is best-effort and never blocks startup.

**Tech Stack:** C++17, Win32 file/process APIs, CMake/CTest.

**Spec:** `docs/superpowers/specs/2026-10-28-nearcast-log-retention-design.md`

## Global Constraints

- Defaults: retain logs for 7 days, at most 100 files, and at most 100 MiB.
- Run cleanup once during file logging initialization; do not add a periodic cleanup thread.
- Never delete the current process log or a log belonging to another live NearCast process.
- Restrict cleanup to `nearcast-*.log` in NearCast's known log directories.
- Cleanup failure must not prevent NearCast startup.
- Preserve existing log names, upload discovery, segment rotation, and logging semantics.
- Run the affected Windows target/test, AXTP boundary check, `git diff --check`, and clean recursive checkout validation.

## Review Focus

- A current process log must survive cleanup; test with a live process ID encoded in the existing filename pattern.
- A file exactly on the age boundary must not be deleted prematurely; test with controlled timestamps.
- Files outside the `nearcast-*.log` pattern must remain untouched; include a sentinel file.
- Cleanup must tolerate sharing/permission failures and still initialize logging; test an undeletable candidate where the platform permits it.
- Count and byte limits must be enforced using deletable files only; test a protected file plus enough ordinary files to exceed both limits.

### Task 1: Add testable retention configuration and cleanup primitives

**Files:**
- Modify: `src/Log.h` (test-only retention overrides)
- Modify: `src/Log.cpp` (retention constants, candidate parsing, cleanup implementation)
- Test: `tests/log_test.cpp`

**Interfaces:**
- Test-only `Log::TestOptions` gains `retentionDays`, `retentionFiles`, and `retentionBytes` fields.
- Internal cleanup receives the resolved log directories and current process identity; it returns no startup-failing error.

- [ ] **Step 1: Write failing tests**
  - Add a test configuring a 1-day/3-file/300-byte policy, creating old, recent, protected-active, and non-matching files, then initializing logging.
  - Assert old files are removed, the newest eligible files remain, the active-process file remains, the sentinel remains, and the new current log is present.
  - Add a test where candidate deletion is unavailable or fails and assert `Log::Initialize(true)` still succeeds and writes a current log.

- [ ] **Step 2: Run `LogTest` to verify the new tests fail**
  - Run the configured Windows `LogTest` target; expected failure is missing retention behavior.

- [ ] **Step 3: Implement cleanup**
  - Use the existing `nearcast-YYYYMMDD-HHMMSS-PID[-segment].log` naming convention to parse PID and treat files for live NearCast processes as protected.
  - Enumerate only the known log directories, de-duplicate paths, and collect file size/last-write time.
  - Delete files older than the resolved age first; then delete oldest safe files while count exceeds the limit or total safe bytes exceed the limit.
  - Skip the current process prefix and any file that cannot be deleted; catch Win32 enumeration/deletion failures and continue.
  - Invoke cleanup once before `OpenLogFileForCurrentProcess`; leave existing segment rotation unchanged.
  - Keep production defaults fixed at 7 days, 100 files, and 100 MiB; expose overrides only under `NEARCAST_LOG_TESTING`.

- [ ] **Step 4: Run `LogTest` to verify the tests pass**
  - Expected: all existing filtering/checkpoint/queue/rotation tests plus retention and failure-tolerance tests pass.

- [ ] **Step 5: Commit the implementation**
  - Commit message: `feat: bound NearCast log retention`

### Task 2: Document and package the retention behavior

**Files:**
- Modify: `docs/superpowers/specs/2026-10-28-nearcast-log-retention-design.md`
- Modify: `scripts/Upload-NearCastLogs.ps1` only if the manifest needs to report runtime retention defaults
- Test: `scripts/Test-NearCastLogUpload.ps1` only if the manifest contract changes

**Interfaces:**
- Existing upload format remains compatible; if a retention summary is added, it is additive and optional.

- [ ] **Step 1: Confirm no upload contract change is required**
  - Verify the uploader still discovers the bounded set and preserves its current manifest fields.

- [ ] **Step 2: Update documentation**
  - Record the production defaults, cleanup timing, protected-file behavior, and best-effort startup behavior.

- [ ] **Step 3: Run the upload dry-run test**
  - Run `scripts/Test-NearCastLogUpload.ps1`; expected: `NearCast log upload checks passed.`

### Task 3: Full verification and repository checks

**Files:**
- No additional source files.

- [ ] **Step 1: Build and run the affected Windows log target**
  - Configure/build the existing Windows test target and run `ctest --test-dir <build> -R LogTest --output-on-failure`.

- [ ] **Step 2: Run boundary and formatting checks**
  - Run `scripts/Test-AxtpDependencyBoundary.ps1` and `git diff --check`.

- [ ] **Step 3: Validate a clean recursive checkout/build**
  - Use an independent checkout at the final commit, initialize/update submodules, and run the affected build/test command without relying on the working tree.

- [ ] **Step 4: Report evidence and remaining limitations**
  - Include actual test commands/results, default retention values, cleanup failure behavior, and any environment-specific test limitation.
