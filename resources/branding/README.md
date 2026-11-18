# NearCast application icon

Original asset: [Launcher 6849:1877](https://www.figma.com/design/VyCrgYgQadCLdj5nSjt0mJ/Launcher?node-id=6849-1877).
The exported `nearcast-app.svg` is unmodified: root 1166×1166, rounded navy plate
and white symbol, with the source frame's clipping preserved. SHA-256:
`3f1c08d8b4e8487acc4426c3f791bb2a7452a354202b9eb1ca7fcf7f3a5780a3`.

Generate ICOs with the librsvg/Cairo DLLs already provided by the Windows SDK
dependency bundle:

```powershell
python scripts/Build-NearCastIcons.py --runtime-bin D:/GitDeps/gstreamer/1.0/msvc_x86_64/bin
```

Each size is rendered directly from the vector: 16, 20, 24, 32, 40, 48, 64, 96,
128 and 256 pixels, stored as 32-bit PNG frames. No raster screenshot, redrawn
geometry, recoloring or external runtime URL is used.

The three existing ICO paths contain identical artwork for compatibility with
the executable, installer and theme resource IDs. Their common SHA-256 is
`b24511ef5e1be15a69c0eac68be87b4ecc60f55e5521e0758ed1924cce4db78a`.
The app keeps its own navy/white contrast in both themes; switching Windows
theme does not invert the artwork. Theme and DPI messages refresh the window
and class icons at their current metric sizes.

The tool writes local size and light/dark background previews, plus a provenance
manifest, under `build-inputs/brand-icon-preview` by default.
