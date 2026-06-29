# NearCast MSI Install Automation

`scripts\Install-NearCastMsi.ps1` is the CI/operator wrapper around `msiexec`.
It resolves paths, handles optional elevation, monitors MSI progress, writes a
verbose MSI log, writes a JSON result file, and validates the installed
`nearcast.exe` version after MSI exits.

## CI Usage

Run from an elevated PowerShell session:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\scripts\Install-NearCastMsi.ps1 `
  -MsiPath .\dist\remote-v0.1.43\NearCast-0.1.43-windows-x64.msi `
  -LogPath .\dist\remote-v0.1.43\nearcast-upgrade.log `
  -ResultPath .\dist\remote-v0.1.43\nearcast-upgrade.result.json `
  -ExpectedVersion v0.1.43 `
  -JsonOnly
```

CI should treat `success: true` in the JSON result as the business success
condition. A plain MSI exit code of `0` is not enough by itself; the wrapper also
checks the installed executable version.

## Operator Usage With UAC

For an interactive desktop session, add `-Elevate` to request UAC elevation:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File .\scripts\Install-NearCastMsi.ps1 `
  -MsiPath .\NearCast-0.1.43-windows-x64.msi `
  -ExpectedVersion v0.1.43 `
  -Elevate
```

If the UAC prompt is cancelled, the script exits with `740` and reports
`UserCancelledOrElevationFailed`.

## Exit Codes

- `0`: install succeeded and installed `nearcast.exe` passed version validation.
- `2`: MSI reported success or reboot-required, but post-install validation failed.
- `3`: invalid arguments, such as a missing MSI path.
- `740`: elevation is required, missing, cancelled, or failed.
- Other non-zero values are the original `msiexec` exit code when possible.
- `3010` from MSI is treated as success only when validation passes; JSON sets
  `rebootRequired: true`.

## Result Fields

Important JSON fields:

- `success`: final business success flag.
- `reason`: normalized reason, for example `Success`,
  `ElevationRequired`, `NearCastExeWasNotReplaced`,
  `InstallCompletedButValidationFailed`, or `MsiExecFailed`.
- `msiexecExitCode`: raw Windows Installer process exit code.
- `logSummary.nearcastFileDecision`: MSI decision for the main executable, such
  as `To be installed; Won't patch; No existing file`.
- `installedExe.productVersion` / `installedExe.fileVersion`: installed file
  version resource.
- `validation.versionMatched`: whether installed `nearcast.exe` matched
  `-ExpectedVersion` or the MSI product version found in the log.

