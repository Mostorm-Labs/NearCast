# NearCast AirPlay Prebuilt Dependencies

This directory is the repository-local AirPlay dependency root used by the
`NEARCAST_ENABLE_AIRPLAY_UXPLAY=AUTO` CMake path.

Expected layout:

```text
third_party/prebuilt/airplay/
  gstreamer/
    1.0/msvc_x86_64/
      bin/
      include/
      lib/pkgconfig/gstreamer-1.0.pc
  vcpkg/
    installed/x64-windows/
      bin/
      include/
      lib/
      share/
  dnssd/
    Include/dns_sd.h
    Lib/x64/dnssd.lib
    Bin/dnssd.dll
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
