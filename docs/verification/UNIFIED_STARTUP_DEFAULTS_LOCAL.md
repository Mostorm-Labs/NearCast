# Unified startup defaults and CLI names

The user requested fresh Unified defaults of capacity 1, auto-fit-content layout,
manual audio control, and the existing exclusive audio mix. Defaults are owned by
NearCast's control/settings composition, not Axent or protocol schema. Persisted
field values and explicit startup overrides continue to win over fresh defaults.
No existing settings file is rewritten. Manual audio requires explicit per-route
enable through the existing UI/control service.

Canonical EXE options are `--profile`, `--settings-file`, `--capacity`, `--layout`,
`--audio-control`, `--audio-mix`, and `--protocols`. The former seven
`--presentation-*` names remain aliases through the same parser and validation.
The settings filename and wire field names do not change. Direct EXE profile
selection remains explicit option, saved profileHint, then legacy.

The BAT now defaults explicitly to Unified, including a no-argument launch.
`-legacy` selects the old host; legacy deep diagnostics requires `-legacy -d`.
The existing `-protocols "airplay,webcast"` convenience form remains supported,
as do quoted/unquoted lists, short EXE flags, and old prefixed aliases. Optional
field overrides remain empty, so the script honors saved values. Native library
path preparation recognizes either profile spelling. Control port 7020 and
loopback scope remain unchanged. No receiver is automatically restarted.

Validation commands:

- `scripts/Test-NearCastLaunchProfiles.ps1`: no-argument/default profile,
  explicit legacy/deep diagnostics, six protocol sets, quoted list, short/old
  names, persisted-field preservation, and rejection of incompatible arguments.
  Uses a mock launcher and never starts a receiver.
- Release `nearcast`, `UnifiedControlServiceTest`, and
  `UnifiedControlHostIntegrationTest`; the real host integration verifies fresh
  settings and media-owner defaults for every isolated protocol selection.
  Existing two-slot/race fixtures explicitly retain their intended policies.
- `scripts/Test-UnifiedAppControl.ps1`: three isolated all-disabled formal App
  runs: short names/defaults, short names/explicit overrides, and old
  aliases/explicit overrides. Checks initial configured/applied facts, six-field
  operations, loaded patched audio dependency, and normal owned-process shutdown.
- Dependency boundary, script-tools checks, whitespace check, and clean
  recursive checkout/build verification.

Evidence root: `C:/Users/NearHub/.codex/local-dev/nearcast-launch-defaults-20261020`.
Detailed outcomes are recorded in that root after execution. The current user
receiver and settings are untouched; automatic observation remains stopped.
The existing patched GStreamer 1.28.4 audio library is retained with SHA256
`2DF776577BF00774845B25F0EA7A53773498BAB15E5DE3FAE5F0124238AA6E6B`.
Software validation does not imply physical media or long-run acceptance.
