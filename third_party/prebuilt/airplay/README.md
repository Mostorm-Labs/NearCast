# NearCast AirPlay Prebuilt Dependencies

This directory is the repository-local AirPlay dependency root used by the
`NEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO` and `ON` CMake paths.

Expected layout:

```text
third_party/prebuilt/airplay/
  gstreamer/
    1.0/msvc_x86_64/
      bin/
      include/
      lib/glib-2.0/include/glibconfig.h
      lib/pkgconfig/gstreamer-1.0.pc
  vcpkg/
    installed/x64-windows/
      bin/
      debug/lib/
      include/
      lib/
      share/
  dnssd/
    Include/dns_sd.h
    Lib/x64/dnssd.lib
    Bin/dnssd.dll
  bonjour/
    Bonjour64.msi
    Bonjour.msi
    bonjoursdksetup.exe
  webview2/
    build/native/include/WebView2.h
```

You can also place the GStreamer SDK root directly at
`third_party/prebuilt/airplay/gstreamer` if it contains `lib/pkgconfig`.

CMake searches this directory before machine-wide defaults such as
`D:/GitDeps`, `%VCPKG_ROOT%`, and `%USERPROFILE%/.nuget`.

The full GStreamer MSVC SDK is several gigabytes, so avoid committing it to a
regular Git history unless the repository is configured for Git LFS or an
external dependency artifact workflow. Local copies in this directory are enough
for developer builds.

CI/release builds restore this layout from a prebuilt dependency archive instead
of storing the binaries in the main repository. The current Windows x64 archive
is published on the [NearCast AirPlay dependencies Release page](https://github.com/Mostorm-Labs/NearCast/releases#release-airplay-deps-windows-x64-20260916-nc-msp-02).
The exact asset URL and SHA-256 used by this branch are pinned in
[`resources/dependencies/windows-unified.lock.json`](../../../resources/dependencies/windows-unified.lock.json).
Configure these GitHub values:

```text
vars.NEARCAST_AIRPLAY_DEPS_URL
vars.NEARCAST_AIRPLAY_DEPS_SHA256
secrets.NEARCAST_AIRPLAY_DEPS_TOKEN  optional, for private release assets
```

The helper scripts are:

```powershell
.\scripts\New-AirPlayDependencyPackage.ps1 -OutputPath dist\nearcast-airplay-deps-windows-x64.zip
.\scripts\Restore-AirPlayDependencies.ps1 -Url <archive-url> -Sha256 <sha256> -RequireSha256
```

The dependency archive should contain the same directory layout shown above and
a `manifest.json` with source/version/license notes. GStreamer runtime packaging
uses a trimmed plugin directory plus the DLL closure under `bin`; if playback
fails because an element is missing, regenerate the package with
`-IncludeAllGStreamerPlugins` as a diagnostic fallback, then trim again.

The trimmed GStreamer runtime must include `gstaudioparsers.dll` and register
the `aacparse` feature. `Restore-AirPlayDependencies.ps1` probes the feature
with the archive's own `gst-inspect-1.0.exe` and plugin scanner, so an archive
that merely contains similarly named DLLs but cannot register `aacparse` is not
considered ready for HID GStreamer packaging.

`bonjour/Bonjour64.msi` is required for AirPlay release packages and must have a
ProductVersion of at least 3.0.0.0. `bonjour/Bonjour.msi` remains in the shared
dependency archive for x86 compatibility, but the NearCast x64 installer and
application only execute `Bonjour64.msi`. NearCast reuses and starts a compatible
Bonjour/mDNSResponder service. If the service is missing or too old, the
installer prerequisite or application startup fallback repairs it silently and
then verifies the service executable version and running state.

`bonjour/bonjoursdksetup.exe` is the signed Apple SDK installer retained only as
a dependency-package build input and MSI extraction fallback. The NearCast x64
product package copies only `Bonjour64.msi` and the optional `Bonjour.msi`; it
does not ship or execute the SDK setup executable.
