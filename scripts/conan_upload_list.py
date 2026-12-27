#!/usr/bin/env python3
"""Write the Conan package list CI publishes to the PlotJuggler Artifactory remote.

The remote is billed by stored and downloaded bytes, so it holds only what ConanCenter
cannot serve: binaries built from source because ConanCenter has none for that recipe
revision and package id, and recipes that are not on ConanCenter at all. A binary
ConanCenter already has is left out, with its recipe when nothing of it is uploaded.

The output is a ``conan list`` package list for ``conan upload --list``. A recipe whose
ConanCenter lookup fails for any reason other than "not found" is left out: uploading
on a guess would mirror ConanCenter binaries, and the next run retries.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from typing import Callable, Optional

LOCAL_CACHE = "Local Cache"


def conan_json(args: list[str]) -> dict:
    result = subprocess.run(["conan", *args, "--format=json"], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise RuntimeError(f"conan {' '.join(args)} failed: {result.stderr.strip()[-400:]}")
    return json.loads(result.stdout)


def local_packages(pattern: str) -> dict:
    """Latest revision of every recipe matching `pattern` in the local cache, with its binaries.

    The package revisions are listed too: `conan upload --list` uploads only the recipe of a
    package id that comes without one.
    """
    return conan_json(["list", f"{pattern}:*#latest"]).get(LOCAL_CACHE, {})


def reference_package_ids(remote: str, ref: str, revision: str) -> Optional[set[str]]:
    """Package ids `remote` holds for `ref#revision`; empty when it lacks the recipe; None when unknown."""
    try:
        listing = conan_json(["list", f"{ref}#{revision}:*", "-r", remote]).get(remote, {})
    except (RuntimeError, json.JSONDecodeError) as error:
        print(f"conan_upload_list: {ref}: {error}", file=sys.stderr)
        return None
    if "error" in listing:
        if "not found" in listing["error"].lower():
            return set()
        print(f"conan_upload_list: {ref}: {listing['error']}", file=sys.stderr)
        return None
    packages = listing.get(ref, {}).get("revisions", {}).get(revision, {}).get("packages", {})
    return set(packages)


def packages_to_upload(local: dict, held_by_reference: Callable[[str, str], Optional[set[str]]]) -> dict:
    """`local` without the binaries the reference remote holds, and without the recipes left empty."""
    upload: dict = {}
    for ref, recipe in local.items():
        for revision, entry in recipe.get("revisions", {}).items():
            packages = entry.get("packages", {})
            if not packages:
                continue
            held = held_by_reference(ref, revision)
            if held is None:
                continue
            missing = {package_id: info for package_id, info in packages.items() if package_id not in held}
            if missing:
                upload.setdefault(ref, {"revisions": {}})["revisions"][revision] = {**entry, "packages": missing}
    return upload


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("pattern", nargs="?", default="*", help="recipe pattern in the local cache")
    parser.add_argument("--reference-remote", default="conancenter")
    parser.add_argument("--output", required=True, help="package list file to write")
    args = parser.parse_args()

    local = local_packages(args.pattern)
    upload = packages_to_upload(local, lambda ref, revision: reference_package_ids(args.reference_remote, ref, revision))
    with open(args.output, "w", encoding="utf-8") as stream:
        json.dump({LOCAL_CACHE: upload}, stream, indent=2)
    binaries = sum(len(entry["packages"]) for recipe in upload.values() for entry in recipe["revisions"].values())
    print(f"conan_upload_list: {binaries} binaries of {len(upload)} recipes to upload ({len(local)} recipes in the cache)")
    for ref in sorted(upload):
        print(f"  {ref}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
