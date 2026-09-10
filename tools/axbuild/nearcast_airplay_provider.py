"""NearCast-owned AxBuild provider for the complete AirPlay runtime closure."""
from __future__ import annotations

from pathlib import Path

from axbuild.archive import extract_zip_safe
from axbuild.contracts import load_sdk_lock
from axbuild.errors import ContractError, IntegrityError
from axbuild.model import (
    ArtifactRef,
    MaterializedArtifact,
    ProviderPlan,
    ReleaseIndex,
    ReleaseIndexRef,
    ResolveRequest,
)


class NearCastAirPlayProvider:
    family = "nearcast-airplay"

    def __init__(self, lock_path: Path):
        self.lock_path = Path(lock_path)

    def _authority(self) -> ReleaseIndexRef:
        ref = load_sdk_lock(self.lock_path)
        if ref.family != self.family:
            raise ContractError(
                f"NearCast AirPlay lock family must be {self.family}"
            )
        return ref

    def index_ref(self, request: ResolveRequest) -> ReleaseIndexRef:
        return self._authority()

    def plan(self, request: ResolveRequest, index: ReleaseIndex) -> ProviderPlan:
        if request.target != "windows-x64":
            raise ContractError(
                f"NearCast AirPlay target is unavailable: {request.target}"
            )
        authority = self._authority()
        try:
            record = index.artifact("runtime", "windows-x64-release")
        except KeyError as exc:
            raise ContractError(
                "NearCast AirPlay runtime is unavailable: windows-x64-release"
            ) from exc

        expected_metadata = {
            "target": "windows-x64",
            "variant": "release",
            "packageContract": "nearcast-airplay-bundle-v1",
            "distributionScope": "internal-ci-only",
        }
        if dict(record.metadata) != expected_metadata:
            raise ContractError(
                "NearCast AirPlay runtime metadata differs from the seed contract"
            )

        ref = ArtifactRef(
            family=self.family,
            kind=record.kind,
            key=record.key,
            identity=record.identity,
            repository=authority.repository,
            release_tag=authority.release_tag,
            asset=record.asset,
            sha256=record.sha256,
            size=record.size,
            metadata=record.metadata,
        )
        return ProviderPlan(
            family=self.family,
            artifacts=(ref,),
            metadata={
                "dependencyShape": "prebuilt-closure",
                "packageContract": "nearcast-airplay-bundle-v1",
                "target": request.target,
            },
        )

    def install(
        self, ref: ArtifactRef, archive: Path, staging_root: Path
    ) -> None:
        extract_zip_safe(archive, staging_root)

    def validate(self, ref: ArtifactRef, materialized_root: Path) -> None:
        required_files = {
            "manifest": materialized_root / "manifest.json",
            "GStreamer pkg-config": materialized_root
            / "gstreamer/1.0/msvc_x86_64/lib/pkgconfig/gstreamer-1.0.pc",
            "GStreamer inspector": materialized_root
            / "gstreamer/1.0/msvc_x86_64/bin/gst-inspect-1.0.exe",
            "GStreamer scanner": materialized_root
            / "gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe",
            "DNS-SD header": materialized_root / "dnssd/Include/dns_sd.h",
            "Bonjour installer": materialized_root / "bonjour/Bonjour64.msi",
            "WebView2 header": materialized_root
            / "webview2/build/native/include/WebView2.h",
        }
        for label, path in required_files.items():
            if not path.is_file():
                raise IntegrityError(
                    f"NearCast AirPlay closure missing {label}: {path}"
                )
        vcpkg_root = materialized_root / "vcpkg/installed/x64-windows"
        if not vcpkg_root.is_dir():
            raise IntegrityError(
                f"NearCast AirPlay closure missing vcpkg root: {vcpkg_root}"
            )

    def environment(
        self,
        plan: ProviderPlan,
        materialized: tuple[MaterializedArtifact, ...],
    ) -> dict[str, str]:
        if len(materialized) != 1:
            raise ContractError(
                "NearCast AirPlay provider must materialize exactly one runtime closure"
            )
        return {"NEARCAST_AIRPLAY_ROOT": str(materialized[0].root)}
