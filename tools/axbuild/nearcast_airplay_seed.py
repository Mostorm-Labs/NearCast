"""Build deterministic AxBuild metadata for NearCast's legacy AirPlay closure."""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import shutil
from typing import Any, Mapping


FAMILY = "nearcast-airplay"
ARTIFACT_KIND = "runtime"
ARTIFACT_KEY = "windows-x64-release"
TARGET = "windows-x64"
VARIANT = "release"
PACKAGE_CONTRACT = "nearcast-airplay-bundle-v1"
REPOSITORY = "Mostorm-Labs/NearCast"
ARCHIVE_ASSET = "nearcast-airplay-runtime-windows-x64-release.zip"
INDEX_ASSET = "nearcast-airplay-sdk-index.json"
PROVENANCE_ASSET = "nearcast-airplay-provenance.json"
RELEASE_NOTES_ASSET = "nearcast-airplay-release-notes.md"
LOCK_CANDIDATE = "nearcast-airplay-sdk.lock.json"

PORTABLE_MANIFEST_FIELDS = (
    "target",
    "layout",
    "gstreamerRoot",
    "gstreamerVersion",
    "bonjourMinimumVersion",
    "bonjourRuntimeVersion",
    "gstreamerScanner",
    "gstreamerScannerSha256",
    "requiredGstreamerFeatures",
    "optionalGstreamerFeatures",
    "resolvedGstreamerPlugins",
    "copiedRuntimeFeatureProbe",
    "vcpkgTriplet",
    "gstreamerPlugins",
)

REQUIRED_FILES = (
    "manifest.json",
    "gstreamer/1.0/msvc_x86_64/lib/pkgconfig/gstreamer-1.0.pc",
    "gstreamer/1.0/msvc_x86_64/bin/gst-inspect-1.0.exe",
    "gstreamer/1.0/msvc_x86_64/libexec/gstreamer-1.0/gst-plugin-scanner.exe",
    "dnssd/Include/dns_sd.h",
    "bonjour/Bonjour64.msi",
    "webview2/build/native/include/WebView2.h",
)
VCPKG_ROOT = "vcpkg/installed/x64-windows"


@dataclass(frozen=True)
class SeedDocuments:
    release_tag: str
    artifact_identity: str
    release_set_id: str
    archive_sha256: str
    archive_size: int
    index: dict[str, object]
    lock: dict[str, object]
    provenance: dict[str, object]


def canonical_bytes(value: object) -> bytes:
    return json.dumps(
        value, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")


def pretty_bytes(value: object) -> bytes:
    return (
        json.dumps(value, sort_keys=True, indent=2, ensure_ascii=False) + "\n"
    ).encode("utf-8")


def _file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def normalize_bundle_manifest(raw: Mapping[str, Any]) -> dict[str, Any]:
    missing = [field for field in PORTABLE_MANIFEST_FIELDS if field not in raw]
    if missing:
        raise ValueError(
            "bundle manifest missing portable field(s): " + ", ".join(missing)
        )
    normalized = {field: raw[field] for field in PORTABLE_MANIFEST_FIELDS}
    try:
        return json.loads(canonical_bytes(normalized))
    except (TypeError, ValueError) as exc:
        raise ValueError(f"bundle manifest contains non-JSON portable data: {exc}") from exc


def _version_tuple(value: object, failure: str) -> tuple[int, ...]:
    if not isinstance(value, str):
        raise ValueError(failure)
    try:
        return tuple(int(part) for part in value.split("."))
    except ValueError as exc:
        raise ValueError(failure) from exc


def _qualify_manifest(normalized: Mapping[str, Any]) -> None:
    if normalized["target"] != TARGET:
        raise ValueError("target must be windows-x64")
    if normalized["layout"] != "third_party/prebuilt/airplay":
        raise ValueError("layout must be third_party/prebuilt/airplay")
    if normalized["copiedRuntimeFeatureProbe"] != "passed":
        raise ValueError("copiedRuntimeFeatureProbe must be passed")
    if _version_tuple(
        normalized["gstreamerVersion"], "GStreamer 1.22 or newer is required"
    ) < (1, 22):
        raise ValueError("GStreamer 1.22 or newer is required")
    if _version_tuple(
        normalized["bonjourRuntimeVersion"],
        "Bonjour 3.0.0.0 or newer is required",
    ) < (3, 0, 0, 0):
        raise ValueError("Bonjour 3.0.0.0 or newer is required")
    if normalized["vcpkgTriplet"] != "x64-windows":
        raise ValueError("vcpkgTriplet must be x64-windows")


def inspect_bundle(bundle_root: Path) -> dict[str, Any]:
    bundle_root = Path(bundle_root)
    if not bundle_root.is_dir():
        raise ValueError(f"bundle root is not a directory: {bundle_root}")

    component_evidence: dict[str, str] = {}
    for relative in REQUIRED_FILES:
        path = bundle_root / relative
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"bundle is missing required file: {relative}")
        component_evidence[relative] = _file_sha256(path)

    vcpkg_root = bundle_root / VCPKG_ROOT
    if vcpkg_root.is_symlink() or not vcpkg_root.is_dir():
        raise ValueError(f"bundle is missing required directory: {VCPKG_ROOT}")
    records: list[bytes] = []
    for path in sorted(vcpkg_root.rglob("*"), key=lambda item: item.as_posix()):
        if path.is_symlink():
            raise ValueError(f"vcpkg subtree contains a symlink: {path.relative_to(bundle_root)}")
        if path.is_file():
            relative = path.relative_to(vcpkg_root).as_posix()
            records.append(
                relative.encode("utf-8")
                + b"\0"
                + _file_sha256(path).encode("ascii")
                + b"\n"
            )
    if not records:
        raise ValueError(f"bundle contains no files under: {VCPKG_ROOT}")
    vcpkg_digest = hashlib.sha256(b"".join(records)).hexdigest()

    return {
        "componentEvidence": component_evidence,
        "vcpkgSubtreeSha256": vcpkg_digest,
    }


def build_seed_documents(
    archive: Path, bundle_root: Path, repository: str
) -> SeedDocuments:
    archive = Path(archive)
    bundle_root = Path(bundle_root)
    if not archive.is_file():
        raise ValueError(f"verified archive is not a file: {archive}")
    if repository != REPOSITORY:
        raise ValueError(f"repository must be {REPOSITORY}")

    manifest_path = bundle_root / "manifest.json"
    try:
        raw_manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as exc:
        raise ValueError(f"invalid bundle manifest: {manifest_path}: {exc}") from exc
    if not isinstance(raw_manifest, dict):
        raise ValueError("bundle manifest root must be an object")
    normalized_manifest = normalize_bundle_manifest(raw_manifest)
    _qualify_manifest(normalized_manifest)
    evidence = inspect_bundle(bundle_root)

    archive_sha256 = _file_sha256(archive)
    archive_size = archive.stat().st_size
    artifact_descriptor = {
        "format": "nearcast-airplay-artifact-identity-v1",
        "family": FAMILY,
        "kind": ARTIFACT_KIND,
        "key": ARTIFACT_KEY,
        "target": TARGET,
        "variant": VARIANT,
        "packageContract": PACKAGE_CONTRACT,
        "archiveSha256": archive_sha256,
        "archiveSize": archive_size,
        "manifest": normalized_manifest,
    }
    artifact_identity = hashlib.sha256(
        canonical_bytes(artifact_descriptor)
    ).hexdigest()
    release_set_descriptor = {
        "format": "nearcast-airplay-release-set-v1",
        "family": FAMILY,
        "artifacts": [artifact_identity],
    }
    release_set_id = hashlib.sha256(
        canonical_bytes(release_set_descriptor)
    ).hexdigest()
    release_tag = f"nearcast-airplay-sdk-v1-{release_set_id[:16]}"

    index: dict[str, object] = {
        "format": "axbuild-release-index-v1",
        "family": FAMILY,
        "releaseSetId": release_set_id,
        "artifacts": [
            {
                "kind": ARTIFACT_KIND,
                "key": ARTIFACT_KEY,
                "identity": artifact_identity,
                "asset": ARCHIVE_ASSET,
                "sha256": archive_sha256,
                "size": archive_size,
                "metadata": {
                    "target": TARGET,
                    "variant": VARIANT,
                    "packageContract": PACKAGE_CONTRACT,
                    "distributionScope": "internal-ci-only",
                },
            }
        ],
    }
    index_sha256 = hashlib.sha256(pretty_bytes(index)).hexdigest()
    lock: dict[str, object] = {
        "format": "axbuild-sdk-lock-v1",
        "family": FAMILY,
        "repository": repository,
        "releaseTag": release_tag,
        "releaseSetId": release_set_id,
        "indexAsset": INDEX_ASSET,
        "indexSha256": index_sha256,
    }
    provenance: dict[str, object] = {
        "format": "nearcast-airplay-provenance-v1",
        "family": FAMILY,
        "repository": repository,
        "releaseTag": release_tag,
        "releaseSetId": release_set_id,
        "artifactIdentity": artifact_identity,
        "distributionScope": "internal-ci-only",
        "externalRedistributionQualified": False,
        "legacyAdoption": True,
        "archive": {
            "asset": ARCHIVE_ASSET,
            "sha256": archive_sha256,
            "size": archive_size,
        },
        "normalizedManifest": normalized_manifest,
        "manifestSha256": evidence["componentEvidence"]["manifest.json"],
        "componentEvidence": evidence["componentEvidence"],
        "vcpkgSubtreeSha256": evidence["vcpkgSubtreeSha256"],
    }
    return SeedDocuments(
        release_tag=release_tag,
        artifact_identity=artifact_identity,
        release_set_id=release_set_id,
        archive_sha256=archive_sha256,
        archive_size=archive_size,
        index=index,
        lock=lock,
        provenance=provenance,
    )


def _release_notes(documents: SeedDocuments) -> bytes:
    return (
        "# NearCast AirPlay SDK seed release\n\n"
        f"Release set: `{documents.release_set_id}`\n\n"
        "This prerelease adopts the exact verified legacy AirPlay dependency "
        "archive for internal NearCast CI use only. External redistribution "
        "has not been qualified.\n"
    ).encode("utf-8")


def write_seed_documents(
    documents: SeedDocuments, archive: Path, output_dir: Path
) -> None:
    archive = Path(archive)
    output_dir = Path(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)

    archive_asset = output_dir / ARCHIVE_ASSET
    if archive.resolve() != archive_asset.resolve():
        shutil.copyfile(archive, archive_asset)
    if (
        archive_asset.stat().st_size != documents.archive_size
        or _file_sha256(archive_asset) != documents.archive_sha256
    ):
        raise ValueError("preserved release archive differs from verified input bytes")

    index_bytes = pretty_bytes(documents.index)
    if hashlib.sha256(index_bytes).hexdigest() != documents.lock["indexSha256"]:
        raise ValueError("lock indexSha256 differs from emitted release index bytes")
    (output_dir / INDEX_ASSET).write_bytes(index_bytes)
    (output_dir / LOCK_CANDIDATE).write_bytes(pretty_bytes(documents.lock))
    (output_dir / PROVENANCE_ASSET).write_bytes(pretty_bytes(documents.provenance))
    (output_dir / RELEASE_NOTES_ASSET).write_bytes(_release_notes(documents))


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Generate deterministic NearCast AirPlay seed-release metadata"
    )
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--bundle-root", type=Path, required=True)
    parser.add_argument("--repository", required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        documents = build_seed_documents(
            args.archive, args.bundle_root, args.repository
        )
        write_seed_documents(documents, args.archive, args.out_dir)
    except (OSError, ValueError) as exc:
        print(str(exc), file=__import__("sys").stderr)
        return 2
    print(documents.release_tag)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
