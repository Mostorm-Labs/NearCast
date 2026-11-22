# NearCast startup interface 1.4

`Run-NearCast.bat -r` is the stable public entry. Its matching PowerShell script
adapts the arguments. Unified RX reads and writes machine preferences in
`%PROGRAMDATA%\NearCast\Settings\receiver-settings.json`. Built-in defaults
apply to fields without a saved or explicit value: Unified, HID+AirPlay,
capacity 1, Presentation, auto-fit-content and manual/exclusive audio.

```
Run-NearCast.bat -r --airplay-password --airplay-name "Meeting Room"
Run-NearCast.bat -r --capacity 4 --protocols "hid,airplay,webcast"
Run-NearCast.bat -r --dry-run --future-option=value
```

On a clean machine `-r` starts HID+AirPlay with AirPlay authentication off.
`-r --airplay-password` is the recommended first launch and enables a random
password for each connection. The switch takes no supplied password.
The RX saves an explicit `--capacity`, `--protocols`, `--airplay-name`, and
`--airplay-password` at startup. Unspecified fields retain their saved values.
If there is no saved or explicit name, RX generates `nearcast-xxxx` at startup
(four lowercase alphanumeric characters).
Capacity accepts 1/2/4/9/16. Protocols accept a unique comma-separated selection
of hid/airplay/webcast, or none. Without saved or explicit values, capacity is
1 and protocols are HID+AirPlay. `-legacy` selects the historical host and its
existing argument behavior.
`-d` requires Legacy. `-path` selects an installed/package executable.

Precedence for each field is explicit argument, saved value, built-in default.
Old Launcher calls and aliases stay supported. New Launcher calls should omit
saved fields during routine startup. The bundled manager uses the validated
package's `settingsOwner` declaration to omit its historical presets. Existing
presentation CLI options remain temporary overrides. Change or restore durable
settings using the [RX settings control contract](../docs/contracts/RX_RECEIVER_SETTINGS.md).

`nearcast-launch-contract.json` is the machine-readable argument/alias/value
reference. The defaults describe a machine with no saved preferences. CI
checks the read-only `nearcast.exe --launch-check` response in an isolated
directory. The probe reads and resolves preferences without starting receivers
or writing preferences. The runner forwards supplied options. Historical
binaries use their own runner.

Unified RX starts in fullscreen. With a startup capacity of at least two and
the layout selector enabled, a click on the picture reveals it by default.
Four seconds of inactivity hide it. Its menu lets users choose Grid or
Presentation and save the automatic entry preference. In Grid, automatic
entry selects Presentation once at least two sources are sharing. Selecting
Grid while sources are sharing pauses automatic entry for that round.
The launcher or WS console can save visibility preferences using
`cast.setPresentationSettings`.
The next launch reads the saved window mode. The legacy `--internal-debug`
switch enables the debug settings button for the current run.

The receiver saves the WS debugger port and LAN listening preference through
`cast.setReceiverSettings`. They take effect at the next start. The defaults
are port 7020 and loopback only. `--control-port`, `--control-bind`, and
`--control-lan` override the endpoint for the current launch.

The Windows Debugger finds the process bound to its selected loopback endpoint
and previews the matching package's launcher command. Packages that declare
`controlEndpointOwner: "receiver"` use the saved endpoint on restart. The
Debugger reconnects to the verified new listener. Historical packages restart
with their current address and port. With LAN listening enabled, **Restart with
local control** uses a temporary loopback binding so the same machine can edit
saved settings.

The adapter embeds generated argument metadata and never reads this external
reference at runtime. `Update-NearCastLaunchAdapter.ps1 -Check` verifies drift
before packaging and in startup tests. Old Launcher BAT/PS1-only deployments
can therefore omit the JSON/reference document without preventing startup.
Neither file stores user preferences. Missing optional reference files do not
relax the required EXE/script package hashes; present files must still match.

Presentation startup preferences:
--presentation-auto-enter true|false (default true),
--presentation-mode manual|automatic, --presentation-sidebar left|right,
--presentation-audio-follow true|false,
--presentation-focus-on-double-click true|false,
--presentation-grid-on-double-click true|false (the previous --presentation-split-on-double-click remains an alias). Defaults are automatic/right,
audio follow on, Focus double click on, Grid double click off. The product UI
saves explicit preference changes. The WS settings command uses
`persist=true` for a durable change and `persist=false` for a temporary one.
`--settings-file` and `--presentation-settings-file` are accepted as retired
options and reported as `legacySettingsFileIgnored`.

Unknown optional options are ignored with notApplied records. Invalid capacity
or protocol options leave the saved setting in effect. Prefer
--future-option=value for future options because historical parsers do not know
their arity. Unmet authentication is an error. Deprecated supported names
remain aliases. Unsupported optional
features can degrade only with an explicit not-applied/unverified result.

The runner prints a launch result path (or uses NEARCAST_LAUNCH_RESULT_PATH).
Its JSON distinguishes validated parameters, process state, and servicesReady.
Process creation or survival alone never proves media/backend readiness. No PIN,
password value, token, private key, or SDP is included in this result.
If the settings write fails, RX can still run with the requested launch values.
The launch result and runner warning report `settingsPersistError`.

Manager's configuration UI always exposes the current capability set. It runs
scripts from the target's matching installed launch bundle, or downloads the
same version's SHA256-verified script-tools. It never substitutes embedded
latest scripts for an old receiver. Historical bundles without a declaration
use a small legacy baseline and explicitly report other requests unverified or
not applied. Their original scripts cannot retrospectively report activation.

EXE, dependencies, runner, contract and package hash receipt form one version
unit. Updating or rolling back selects the matching unit. Startup itself does
not install, stop, restart, or replace an existing receiver.

Layout starts in Presentation, including while waiting for the first source.
Complete source withdrawal returns to Grid. Auto-enter Presentation is a separate
live preference, default on: the next round enters Sidebar at two presented
sources, and enabling it with two sources enters immediately. Explicit Grid
selection suppresses auto-entry until all sources withdraw; it does not turn
off the preference. Disabling auto-entry does not exit an existing Presentation.
Automatic/Manual controls primary selection only inside Presentation.
The auto-entry preference can be set in the window, control debugger or via
--presentation-auto-enter at startup. The
existing --layout flag describes Content adaptation, independently of that UI
Layout. The current control contract uses layoutMode=grid/presentation and
contentAdaptation=fixed/auto-fit. --layout also accepts fixed/auto-fit and the
--content-adaptation alias, while retaining the original CLI spellings.
--presentation-enabled is retired: it is reported as not applied and no longer
gates double-click entry.
