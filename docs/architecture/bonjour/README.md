# NearCast Bonjour dependency flow

This directory contains the source and rendered reference for NearCast's
Bonjour dependency lifecycle across dependency packaging, installation, and
AirPlay startup fallback.

Files:

- `nearcast-bonjour-flow.mmd`: Mermaid source.
- `nearcast-bonjour-flow.svg`: scalable rendered diagram.
- `nearcast-bonjour-flow.png`: raster preview.
- `puppeteer-config.json`: Mermaid CLI browser configuration used for rendering.

Render from the repository root with Mermaid CLI:

```powershell
mmdc `
  -i docs\architecture\bonjour\nearcast-bonjour-flow.mmd `
  -o docs\architecture\bonjour\nearcast-bonjour-flow.svg `
  -p docs\architecture\bonjour\puppeteer-config.json
```

The documented implementation boundary is:

- Minimum accepted Bonjour service executable version: `3.0.0.0`.
- NearCast x64 automatic repair executes only `Bonjour64.msi`.
- `Bonjour.msi` is retained only as an optional x86 dependency-archive asset.
- `bonjoursdksetup.exe` is retained as a signed build-time extraction fallback. It is not copied into the NearCast runtime and is never executed by the installer or application startup path.
- Client `dnssd.dll` and daemon-version combination validation is not part of
  the current gate.
