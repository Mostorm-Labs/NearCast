"""Resolve the NearCast AirPlay dependency closure through AxBuild."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

if __package__ in {None, ""}:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from axbuild.errors import AxBuildError
from axbuild.model import ResolveRequest
from axbuild.provider import ProviderRegistry

from tools.axbuild.nearcast_airplay_provider import NearCastAirPlayProvider


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Resolve NearCast's AirPlay runtime through AxBuild"
    )
    parser.add_argument("--lock", type=Path, required=True)
    parser.add_argument("--store", type=Path, required=True)
    parser.add_argument("--target", required=True)
    parser.add_argument("--mirror")
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("--facts-out", type=Path)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    registry = ProviderRegistry()
    registry.register(NearCastAirPlayProvider(args.lock))
    request = ResolveRequest(
        repo_root=Path(__file__).resolve().parents[2],
        target=args.target,
        store_root=args.store,
        mirror=args.mirror,
        offline=args.offline,
    )
    try:
        result = registry.resolve("nearcast-airplay", request)
        if args.facts_out is not None:
            args.facts_out.parent.mkdir(parents=True, exist_ok=True)
            args.facts_out.write_text(
                json.dumps(result.facts, sort_keys=True, indent=2) + "\n",
                encoding="utf-8",
            )
    except (AxBuildError, OSError, ValueError) as exc:
        print(str(exc), file=sys.stderr)
        return 2

    for name, value in sorted(result.environment.items()):
        print(f"{name}={value}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
