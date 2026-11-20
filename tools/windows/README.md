# NearHub Cast Windows tools

Use **NearHub Cast Debugger → Tools** for version management and local receiver
control. Use **Diagnostics** for GStreamer checks and feedback. Build the application from the
[debugger project](../../control-plane-ws-debugger/README.md). The script-tools
archive places the debugger and the existing BAT entry points in its root.

## mDNS diagnostics

`NearCastMdnsDiagnostics.exe` collects read-only evidence for Bonjour/mDNS and
AirPlay discovery, including services, UDP 5353 endpoints, adapters, firewall
profiles and relevant receiver log lines. Select English or Chinese in the UI
and export a JSON report. The script-tools archive includes this executable in
`diagnostics`.

Rebuild with `scripts/Build-NearCastMdnsDiagnostics.ps1`. To collect from a
terminal, use `scripts/Invoke-NearCastMdnsDiagnostics.ps1 -JsonLines -OutputPath
.\nearcast-mdns-report.json`.

## Device pairing

`NA20-NT10-Tail-Tool.exe` handles NA20 to NT10 pairing and provisioning. The
script-tools archive places it alongside the Axent-owned `axtpctl.exe`
command-line utility in `device-tools`.
