# NearCast scripts

## Operator entry points

- `Install-NearCast.bat`: install a local MSI, list releases, or install a
  selected online version.
- `InstallRun-NearCast.bat`: install and then start the receiver.
- `Run-NearCast.bat`: start using the target version's matching launch bundle.
- `Restart-NearCast.bat` / `Stop-NearCast.bat`: retain their existing process
  scope, parameters and exit codes.
- `Download-NearCastScriptTools.bat`: download and verify script tools.
- `Upload-NearCastLogs.bat`: collect logs; `-DryRun` creates a local archive.

The startup parameter contract and historical aliases are documented in
[STARTUP_CONTRACT.md](STARTUP_CONTRACT.md). Keep these entry points compatible
when consolidating their implementations, including PowerShell parameters,
environment-variable inputs, JSON results and process exit codes.

## Diagnostics and development

- `Invoke-NearCastMdnsDiagnostics.ps1` collects discovery evidence without
  changing the running receiver; `Run-NearCastMdnsDiagnostics.bat` builds and
  opens its GUI from a source checkout.
- `Check-NearCastGStreamer.ps1` checks the runtime and codec factories.
- `Test-GStreamerH265HardwareDecode.ps1` additionally verifies a supplied real
  bitstream and D3D11Memory negotiation. It remains useful independently of the
  general codec checks.
- `Run-nearcast-Diagnostics.ps1` is retained for the explicit Legacy diagnostic
  launch path, including its existing callers and package receipts.
- `Restore-DevelopmentProtocol.ps1` restores the hash-verified protocol archive
  for local development. It remains a manual entry point.
- `Package-NearCast-InstallerTools.ps1` remains a compatibility forwarder to
  `Package-NearCast-ScriptTools.ps1`.

## Retired investigations

Removed on 2026-11-17:

- `Run-AirPlayFreezeDiagnostics.ps1`: an old investigation launcher whose
  Legacy-only arguments were ignored by the current Unified default. Use the
  supported startup entry and current diagnostic tools above.
- `Build-UxPlayAvSyncVariants.ps1`: built three historical A/V sync strategies
  through a CMake option that no longer exists. Use the normal CMake build and
  the current audio/lifecycle regression tests.

Neither investigation script had a tracked caller or was included in the
released script-tools package. Public compatibility forwarders and active
manual tools are retained even when no tracked caller exists.
