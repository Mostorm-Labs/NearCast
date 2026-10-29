# Startup contract and versioned manager implementation

Current authority: the user's 2026-10-23 startup requirements and seven accepted
annotations in this chat. They supersede product setting persistence for the
shipping host; AXTP wire definitions are unchanged. Repository identity is
github.com/Mostorm-Labs/NearCast; anchor is
6f4f79e966f8c8a894160f035ba246b61c7e2e24 (ancestor).

## Execution closure contract

- Required: retain Run-NearCast.bat entry/old name and random-password flags;
  move parsing to PowerShell; EXE defaults Unified, HID+AirPlay, capacity 1;
  eliminate shipping-host settings-file reads/writes; launcher alone remembers
  startup preferences; retain live runtime changes with persistence unsupported.
- Required: document/machine-describe arguments, defaults, aliases, unsupported
  options; package both descriptions and matching scripts; manager uses installed
  version's runner (or verified matching tools), latest configuration controls;
  expose ignored/degraded requests; update Windows build/release checks.
- Forbidden: receiver replacement/stop/restart, observation revival, media/audio
  policy changes, private identity/recording access, push/tag/Release creation,
  AXTP wire changes, modifying audio-branch worktree or its untracked PCM.
- Verification: script/manager argument tests including Unicode/spaces and
  unknown flags, invalid known values; manager compiled self-tests and version
  pairing/mismatch tests; EXE non-launch configuration probe; isolated host live
  settings/no persistence regression; packaging/hash checks; affected Windows
  build/CTest; dependency boundary, diff check, clean recursive local checkout.
- Evidence: local commands/logs, exact baseline and local result, documented
  local submodule object sources. Hosted CI execution is optional, no release
  run is authorized or required; workflow syntax/check content is required.
- Terminal success: all required changes and local checks completed, limitations
  reported accurately. Test fixtures never connect senders or production ports.
- Terminal blockers: authority conflict, missing required input, environment
  blocker, unresolved verification failure, new high-impact failure mode.
- Return policy: continue_until_terminal_state: true. Local implementation only;
  no formal independent Gate verdict is implied.

Implementation owner: scripts/manager own startup adaptation and preferences;
NearCast owns defaults/live settings policy. Runtime/protocol mechanisms remain
in Axent. Unknown optional options may degrade with an explicit not-applied
record; malformed known options and unmet authentication requirements fail.

## Local reproduction and evidence

The implementation branch is `codex/startup-contract-manager`, based on the
audio branch checkpoint above. Dependencies retain their existing Git links.
For this machine's offline recursive checkout, local object sources are the
corresponding `third_party` directories in
`C:/Users/NearHub/.codex/worktrees/7f28/NearCast`; use explicit per-submodule
local URL overrides and `protocol.file.allow=always` during initialization.
Do not rewrite `.gitmodules` or change pins for this convenience.

Local evidence/build root:
`C:/Users/NearHub/.codex/local-dev/nearcast-startup-contract-20261023`.
The SDK is the existing patched GStreamer 1.28.4 package; the required
`gstaudio-1.0-0.dll` SHA256 remains
`2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B`.

Verification entry points: `Test-NearCastLaunchProfiles.ps1 -Executable ...`,
`Test-NearCastScriptTools.ps1`, `Test-AxtpDependencyBoundary.ps1`, compiled
Tools Manager self-tests (including `--self-test-launch-options`), CTest's
Unified control/host and AirPlay prompt/hidden startup tests,
`Test-UnifiedAppControl.ps1 -UsePackagedRunner`, and
`Test-NearCastLaunchPackage.ps1 -PackageRoot ... -ToolsArchive ...`.
The packaged-runner integration uses its own test data, port, and process;
it does not perform sender, production identity, or perceptual media testing.
Clean recursive checkout/build logs are retained outside the source tree.
Hosted Windows CI and an actual MSI installation remain external validation;
no workflow, tag, or release is dispatched by this local task.
