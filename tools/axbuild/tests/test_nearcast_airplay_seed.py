from __future__ import annotations

import json
from pathlib import Path
import tempfile
import unittest

from tools.axbuild.nearcast_airplay_seed import (
    build_seed_documents,
    inspect_bundle,
    write_seed_documents,
)


ARCHIVE_BYTES = b"nearcast-airplay-legacy-archive\x00v1"


class NearCastAirPlaySeedTests(unittest.TestCase):
    def _manifest(self, **overrides: object) -> dict[str, object]:
        manifest: dict[str, object] = {
            "target": "windows-x64",
            "layout": "third_party/prebuilt/airplay",
            "gstreamerRoot": "gstreamer/1.0/msvc_x86_64",
            "gstreamerVersion": "1.24.5",
            "bonjourMinimumVersion": "3.0.0.0",
            "bonjourRuntimeVersion": "3.1.0.1",
            "gstreamerScanner": "gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe",
            "gstreamerScannerSha256": "a" * 64,
            "requiredGstreamerFeatures": ["aacparse"],
            "optionalGstreamerFeatures": ["h264parse"],
            "resolvedGstreamerPlugins": ["libgstaudioparsers.dll"],
            "copiedRuntimeFeatureProbe": "passed",
            "vcpkgTriplet": "x64-windows",
            "gstreamerPlugins": "feature-derived-minimal",
            "createdAt": "2026-09-10T00:00:00Z",
            "sources": {"gstreamer": "C:\\local\\gstreamer"},
        }
        manifest.update(overrides)
        return manifest

    def _write_bundle(self, root: Path, manifest: dict[str, object]) -> None:
        files = {
            "manifest.json": json.dumps(manifest, sort_keys=True).encode("utf-8"),
            "gstreamer/1.0/msvc_x86_64/lib/pkgconfig/gstreamer-1.0.pc": b"Version: 1.24.5\n",
            "gstreamer/1.0/msvc_x86_64/bin/gst-inspect-1.0.exe": b"gst-inspect",
            "gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe": b"plugin-scanner",
            "dnssd/Include/dns_sd.h": b"dns-sd-header",
            "bonjour/Bonjour64.msi": b"bonjour-msi",
            "webview2/build/native/include/WebView2.h": b"webview2-header",
            "vcpkg/installed/x64-windows/.axbuild-present": b"present",
            "vcpkg/installed/x64-windows/bin/runtime.dll": b"runtime-dll",
        }
        for relative, content in files.items():
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)

    def _build(self, root: Path, **manifest_overrides: object):
        bundle = root / "bundle"
        archive = root / "source.zip"
        archive.write_bytes(ARCHIVE_BYTES)
        self._write_bundle(bundle, self._manifest(**manifest_overrides))
        return build_seed_documents(archive, bundle, "Mostorm-Labs/NearCast")

    def test_identity_ignores_legacy_created_at_and_local_sources(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            first_root = root / "first"
            second_root = root / "second"
            first_root.mkdir()
            second_root.mkdir()

            first = self._build(first_root)
            second = self._build(
                second_root,
                createdAt="2030-01-01T00:00:00Z",
                sources={"gstreamer": "D:\\another-machine\\gstreamer"},
            )

            self.assertEqual(
                first.artifact_identity,
                "ee476ba9976629f660c6f0ffbc1f2be9bc2a2981844d3e3c3e61da6a395f6fa4",
            )
            self.assertEqual(
                first.release_set_id,
                "bc359ca78ae3db8c32e2adf38c5bd18d8073f9c619d3db4e2c445c559aaeb302",
            )
            self.assertEqual(first.artifact_identity, second.artifact_identity)
            self.assertEqual(first.release_set_id, second.release_set_id)

    def test_qualification_rejects_wrong_target(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaisesRegex(ValueError, "target must be windows-x64"):
                self._build(Path(temporary), target="windows-arm64")

    def test_qualification_rejects_failed_runtime_feature_probe(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaisesRegex(
                ValueError, "copiedRuntimeFeatureProbe must be passed"
            ):
                self._build(Path(temporary), copiedRuntimeFeatureProbe="failed")

    def test_qualification_rejects_old_gstreamer(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaisesRegex(
                ValueError, "GStreamer 1.22 or newer is required"
            ):
                self._build(Path(temporary), gstreamerVersion="1.20.7")

    def test_inspection_rejects_an_incomplete_bundle(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            bundle = Path(temporary) / "bundle"
            self._write_bundle(bundle, self._manifest())
            (bundle / "dnssd/Include/dns_sd.h").unlink()

            with self.assertRaisesRegex(ValueError, "dnssd/Include/dns_sd.h"):
                inspect_bundle(bundle)

    def test_documents_are_axbuild_compatible_and_internal_only(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            documents = self._build(Path(temporary))

            self.assertEqual(documents.index["format"], "axbuild-release-index-v1")
            self.assertEqual(documents.index["family"], "nearcast-airplay")
            artifact = documents.index["artifacts"][0]
            self.assertEqual(artifact["kind"], "runtime")
            self.assertEqual(artifact["key"], "windows-x64-release")
            self.assertEqual(artifact["size"], len(ARCHIVE_BYTES))
            self.assertEqual(documents.lock["format"], "axbuild-sdk-lock-v1")
            self.assertEqual(documents.lock["releaseTag"], documents.release_tag)
            self.assertEqual(
                documents.provenance["distributionScope"], "internal-ci-only"
            )
            self.assertFalse(
                documents.provenance["externalRedistributionQualified"]
            )
            self.assertTrue(documents.provenance["legacyAdoption"])
            self.assertNotIn(
                "sources", documents.provenance["normalizedManifest"]
            )
            self.assertNotIn(
                "createdAt", documents.provenance["normalizedManifest"]
            )
            self.assertIn("manifest.json", documents.provenance["componentEvidence"])
            self.assertRegex(
                documents.provenance["vcpkgSubtreeSha256"], r"^[0-9a-f]{64}$"
            )

    def test_write_preserves_archive_bytes_and_exact_index_digest(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            documents = self._build(root)
            output = root / "release"

            write_seed_documents(documents, root / "source.zip", output)

            archive_asset = output / "nearcast-airplay-runtime-windows-x64-release.zip"
            self.assertEqual(archive_asset.read_bytes(), ARCHIVE_BYTES)
            index_bytes = (output / "nearcast-airplay-sdk-index.json").read_bytes()
            import hashlib

            self.assertEqual(
                documents.lock["indexSha256"], hashlib.sha256(index_bytes).hexdigest()
            )
            self.assertTrue((output / "nearcast-airplay-provenance.json").is_file())
            self.assertTrue((output / "nearcast-airplay-release-notes.md").is_file())
            self.assertTrue((output / "nearcast-airplay-sdk.lock.json").is_file())


if __name__ == "__main__":
    unittest.main()
