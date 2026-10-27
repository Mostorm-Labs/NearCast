# NearCast startup interface 1.2

`Run-NearCast.bat -r` is the stable public entry. Its matching PowerShell script
owns argument adaptation. EXE owns defaults: Unified, HID+AirPlay, capacity 1,
Presentation layout, auto-fit-content, manual/exclusive audio. Receiver settings files are neither
loaded nor written. Nonsecret startup preferences belong to Launcher.

```
Run-NearCast.bat -r --airplay-password --airplay-name "Meeting Room"
Run-NearCast.bat -r --capacity 4 --protocols "hid,airplay,webcast"
Run-NearCast.bat -r --dry-run --future-option=value
```

No password flag means no AirPlay password; `--airplay-password` means a random
password for each connection, not a supplied/static password. With no name,
EXE generates `nearcast-xxxx` at startup (four lowercase alphanumeric characters).
Capacity accepts 1/2/4/9/16. Protocols accept a unique comma-separated selection
of hid/airplay/webcast, or none. Omitting them means capacity 1 and HID+AirPlay,
regardless of old saved files. `-legacy` explicitly selects the historical host.
`-d` requires Legacy. `-path` selects an installed/package executable.

`nearcast-launch-contract.json` is the machine-readable argument/alias/value
reference. Defaults there document EXE defaults; CI compares the non-launching
`nearcast.exe --launch-check` response to them. The runner does not inject a
second set of product defaults. This probe is not sent to historical binaries.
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
audio follow on, Focus double click on, Grid double click off. Runtime UI/AXTP
changes are live but volatile. Capability supportsPersistence is false;
persist=true is rejected, never silently converted to a save. A retired
--settings-file is consumed and explicitly reported not applied, never read.

Unknown optional options are ignored with notApplied records. Prefer
--future-option=value for future options because historical parsers do not know
their arity. Known invalid/missing values are errors. Unmet authentication is
an error. Deprecated supported names remain aliases. Unsupported optional
features can degrade only with an explicit not-applied/unverified result.

The runner prints a launch result path (or uses NEARCAST_LAUNCH_RESULT_PATH).
Its JSON distinguishes validated parameters, process state, and servicesReady.
Process creation or survival alone never proves media/backend readiness. No PIN,
password value, token, private key, or SDP is included in this result.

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
