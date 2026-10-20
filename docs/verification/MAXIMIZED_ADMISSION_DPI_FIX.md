# Maximized source-admission viewport regression

Baseline: `d80986d437730d77e07570341bb644ceadaee17a`.

At 200% display scaling, the Unified receiver made only its UI thread
Per-Monitor V2 aware. GStreamer/DXGI workers retained the process's default
DPI-unaware context. First negotiation and later input caps renegotiation
therefore sized the swapchain using virtualized client coordinates. A resize
on the aware UI thread temporarily restored the physical client dimensions.

`AirPlayUnifiedReceiver` now embeds a Per-Monitor V2 process manifest, with
Per-Monitor fallback. The declaration takes effect before worker creation.
The compositor's fixed logical canvas, layout policy, protocol lifecycle,
and audio libraries are unchanged. Native presentation tests use the same
manifest as the receiver.

The native WebView fixture also projects its probe points from the actual
client extent and DPI. Its old 96-DPI constants could miss the banner or toolbar
at 200% scaling. Geometry unit tests retain independent numeric expectations;
the integration test still checks the real native clip region, per-source
reveal, idle fade, persistent banner, and both shutdown paths. A synchronous
timer tick applies the queued fixture frame before sending a synthetic click.

Run the Windows regression with the configured GStreamer runtime:

```powershell
ctest --test-dir <build> -R '^PresentationNativeViewportTest$' --output-on-failure
```

The fixture owns a hidden native host and supplies synthetic red video. It
reads only its own D3D11 swapchain backbuffer, never the desktop. The graph
starts at 640x360; the host grows before the first source arrives. It checks
actual backbuffer dimensions and red-content bounds after first admission,
second admission, withdrawal, readmission, restored size, portrait letterboxing,
and fullscreen-sized output. Different input frame rates exercise downstream
caps renegotiation. Expected bounds must remain stable before each phase passes.

On this 200% DPI machine, the unmodified receiver configuration failed the
first phase: client 1920x1080, swapchain and content only 960x540. With the
process manifest, the same phase produces 1920x1080 with content spanning
0,0 through 1919,1079. This regression establishes the native viewport fix;
real AirPlay/WebCast playback after deploying the new executable remains a
separate hardware check. The existing fixed-SHA long-run process is not
restarted or replaced by these tests.
