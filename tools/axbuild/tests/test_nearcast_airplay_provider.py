from __future__ import annotations

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import shutil
import tempfile
import unittest
import zipfile

from axbuild.errors import ContractError
from axbuild.model import ResolveRequest
from axbuild.provider import ProviderRegistry

from tools.axbuild.nearcast_airplay_provider import NearCastAirPlayProvider
from tools.axbuild.nearcast_airplay_seed import (
    build_seed_documents,
    write_seed_documents,
)
from tools.axbuild.resolve_nearcast_airplay import main as resolve_main


class NearCastAirPlayProviderTests(unittest.TestCase):
    def _manifest(self) -> dict[str, object]:
        return {
            "target": "windows-x64",
            "layout": "third_party/prebuilt/airplay",
            "gstreamerRoot": "gstreamer/1.0/msvc_x86_64",
            "gstreamerVersion": "1.24.5",
            "bonjourMinimumVersion": "3.0.0.0",
            "bonjourRuntimeVersion": "3.1.0.1",
            "gstreamerScanner": "gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe",
            "gstreamerScannerSha256": "a" * 64,
            "requiredGstreamerFeatures": ["aacparse"],
            "optionalGstreamerFeatures": [],
            "resolvedGstreamerPlugins": ["libgstaudioparsers.dll"],
            "copiedRuntimeFeatureProbe": "passed",
            "vcpkgTriplet": "x64-windows",
            "gstreamerPlugins": "feature-derived-minimal",
            "createdAt": "2026-09-10T00:00:00Z",
            "sources": {"gstreamer": "C:\\local\\gstreamer"},
        }

    def _write_bundle(self, root: Path) -> None:
        files = {
            "manifest.json": json.dumps(self._manifest(), sort_keys=True).encode("utf-8"),
            "gstreamer/1.0/msvc_x86_64/lib/pkgconfig/gstreamer-1.0.pc": b"Version: 1.24.5\n",
            "gstreamer/1.0/msvc_x86_64/bin/gst-inspect-1.0.exe": b"gst-inspect",
            "gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe": b"plugin-scanner",
            "dnssd/Include/dns_sd.h": b"dns-sd-header",
            "bonjour/Bonjour64.msi": b"bonjour-msi",
            "webview2/build/native/include/WebView2.h": b"webview2-header",
            "vcpkg/installed/x64-windows/.axbuild-present": b"present",
        }
        for relative, content in files.items():
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)

    def _write_archive(self, bundle: Path, archive: Path) -> None:
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_STORED) as output:
            for path in sorted(bundle.rglob("*")):
                if path.is_file():
                    info = zipfile.ZipInfo(path.relative_to(bundle).as_posix())
                    info.date_time = (2026, 9, 10, 0, 0, 0)
                    output.writestr(info, path.read_bytes())

    def _fixture(self, root: Path) -> tuple[Path, Path, Path, Path]:
        repo_root = root / "repo"
        bundle = root / "bundle"
        mirror = root / "mirror"
        store = root / "store"
        repo_root.mkdir()
        self._write_bundle(bundle)
        archive = root / "source.zip"
        self._write_archive(bundle, archive)
        documents = build_seed_documents(archive, bundle, "Mostorm-Labs/NearCast")
        release_root = mirror / documents.release_tag
        write_seed_documents(documents, archive, release_root)
        lock = repo_root / "nearcast-airplay-sdk.lock.json"
        shutil.copyfile(release_root / "nearcast-airplay-sdk.lock.json", lock)
        return repo_root, mirror, store, lock

    def test_clean_store_materialization_replays_offline_without_mirror(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            repo_root, mirror, store, lock = self._fixture(Path(temporary))
            registry = ProviderRegistry()
            registry.register(NearCastAirPlayProvider(lock))

            first = registry.resolve(
                "nearcast-airplay",
                ResolveRequest(
                    repo_root=repo_root,
                    target="windows-x64",
                    store_root=store,
                    mirror=str(mirror),
                    offline=False,
                ),
            )
            self.assertTrue(
                Path(first.environment["NEARCAST_AIRPLAY_ROOT"]).is_dir()
            )

            shutil.rmtree(mirror)
            second = registry.resolve(
                "nearcast-airplay",
                ResolveRequest(repo_root, "windows-x64", store, offline=True),
            )

            self.assertFalse(second.facts["networkUsed"])
            self.assertEqual(second.facts["index"]["source"], "store")
            self.assertEqual(second.facts["artifacts"][0]["source"], "store")

    def test_provider_rejects_non_windows_x64_request(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            repo_root, mirror, store, lock = self._fixture(Path(temporary))
            registry = ProviderRegistry()
            registry.register(NearCastAirPlayProvider(lock))

            with self.assertRaisesRegex(
                ContractError, "NearCast AirPlay target is unavailable: linux-x64"
            ):
                registry.resolve(
                    "nearcast-airplay",
                    ResolveRequest(repo_root, "linux-x64", store, str(mirror)),
                )

    def test_cli_emits_environment_and_writes_resolution_facts(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            repo_root, mirror, store, lock = self._fixture(Path(temporary))
            facts = repo_root / "build" / "airplay-facts.json"
            output = io.StringIO()

            with redirect_stdout(output):
                exit_code = resolve_main(
                    [
                        "--lock",
                        str(lock),
                        "--store",
                        str(store),
                        "--target",
                        "windows-x64",
                        "--mirror",
                        str(mirror),
                        "--facts-out",
                        str(facts),
                    ]
                )

            self.assertEqual(exit_code, 0)
            self.assertRegex(output.getvalue(), r"^NEARCAST_AIRPLAY_ROOT=.+\n$")
            payload = json.loads(facts.read_text(encoding="utf-8"))
            self.assertEqual(payload["family"], "nearcast-airplay")
            self.assertEqual(payload["target"], "windows-x64")


if __name__ == "__main__":
    unittest.main()
