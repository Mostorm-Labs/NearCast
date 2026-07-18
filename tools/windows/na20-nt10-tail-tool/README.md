# NA20 -> NT10 Tail Configuration Tool

This directory is a checked-in copy of the NA20-to-NT10 provisioning tool
workspace. The two original folders remain separate:

- `outputs/` contains the runnable single-file GUI, BAT wrapper, PowerShell
  implementation, usage documentation, and command-line tool dependencies.
- `work/` contains the C# UI source, application manifest, UI preview,
  inspection copies, and the GUI build script.

The top-level runtime log from the original workspace is intentionally not
included.

## Use

For the single-file GUI, run:

```text
outputs\\NA20-NT10-Tail-Tool.exe
```

For the script workflow, run:

```bat
outputs\\run-write-na20-ap-to-nt10-tail.bat
```

The default NA20 PID is `0x2582`. The UI exposes all command parameters and
keeps the empty NT10 MAC placeholder as a single-space argument.

## Rebuild the GUI

From this directory on Windows:

```powershell
.\\work\\Build-NA20-NT10-Tail-Tool.ps1
```

The build reads only from this subtree and writes the generated EXE to
`outputs/`; it does not modify the NearCast source tree or the repository-level
Tools Manager.
