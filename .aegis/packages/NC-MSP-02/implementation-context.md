# NC-MSP-02 Implementation Context — P31 Repair Iteration 2

## Resume

- Task anchor: `3b3286e5aff8126c46413ae2242bded2f055963f`.
- Accepted C++ implementation: `32cce9435c3d330281c13a1d515b30a62608e552`.
- Resume cursor: `020832f30edb0884d23726b3b797d09994f64156`.
- Do not replay or modify the C++ foundation.

## Already resolved

Replacement dependency `airplay-deps-windows-x64-20260916-nc-msp-02` is published, Actions variables select it, and SHA-256 is `6878eaa958e4177b517c157b492929374fa01fde41c801e99f653c5c9bab4db0`. Hosted run `35049681708` restored that exact asset, built successfully, passed presentation verification and all 33 CTests, including the NC-MSP-02, Legacy HID, and EmbeddedAxentSource tests. Do not republish the dependency.

## Remaining root cause

`scripts/Package-NearCast-Windows.ps1` derives copied plugins from Legacy HID/AirPlay feature probes. UnifiedPresentation is not an explicit packaging input, so `gstaudiomixer.dll` is omitted from the final package even though it exists in the source dependency. The canonical Package step then fails its packaged READY-to-NULL smoke.

## Authorized repair

Only these source files may change:

- `scripts/Package-NearCast-Windows.ps1`
- `scripts/Test-NearCastScriptTools.ps1`

Make the UnifiedPresentation factory profile an explicit input to source probing, feature-derived plugin selection, packaged-runtime probing and manifest evidence. Preserve minimal feature-derived packaging; `-IncludeAllGStreamerPlugins` is not an acceptable workaround. Add deterministic script regression coverage.

## First incomplete action

Confirm HEAD descends from `020832f...` with no source delta after the cursor. Add a failing script regression for the missing Unified factory closure, make the smallest packager fix, then run script tools and canonical Windows hosted verification through Package and artifact upload.

If any new failure needs edits outside the two authorized scripts, fail closed and classify it.
