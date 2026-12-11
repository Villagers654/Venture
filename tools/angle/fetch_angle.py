#!/usr/bin/env python3
"""Installs Venture's pinned ANGLE build (Vulkan DLLs/shared libraries).

ANGLE is built in its own repository, github.com/Villagers654/venture-angle
(branch `venture`; venture/build.py), and published there as release
venture-<commit12>. This downloads the pinned release's archive for a target,
checks its SHA-256 and every file the manifest lists, unpacks it once per
machine under the data root (dev-cache/angle/releases) and links it as
.deps/angle/<upstream>[-linux-arm64], where the build finds it
(cmake/AngleRoot.cmake).

  python tools/angle/fetch_angle.py                      the host (Windows x64 or Linux x64)
  python tools/angle/fetch_angle.py --target linux-arm64 any host (cross builds), or an arm64 host

To change ANGLE: commit to venture-angle, wait for its release, and set COMMIT
and ASSETS below from the release's SHA256SUMS (--pin <commit> does it).
"""
from __future__ import annotations
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.venture_paths import data_dir

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import stat
import subprocess
import tarfile
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
REPO = "Villagers654/venture-angle"
# The venture-angle commit whose release Venture uses, and the upstream ANGLE
# commit it is based on (the .deps slot and Chromium's toolchain pins).
COMMIT = "9947b5652cdf5266f7e41d367a136dffba88bf99"
UPSTREAM = "d2e5e488da0c6215f8276e5b8d992a4a6ec20c32"
# SHA-256 of each release archive (its SHA256SUMS).
ASSETS = {
    "linux-arm64": "c3167fc5bdda3b8a837afb7a20cfe1641e8027f4bc16bed439a4345a41d565f9",
    "linux-x64": "0cbcb1d5b5bb898bd843035f23200a747b092cd2ae65aa31c2f5254ea496793c",
    "windows-x64": "afd1bf36e09e48324c1463bc3050330010c7038a1c2530df0e2d6c42c0e06f8b",
}


def sha(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def get(url: str) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": "venture-build"})
    with urllib.request.urlopen(request, timeout=120) as response:
        return response.read()


def valid(path: Path, target: str) -> bool:
    try:
        manifest = json.loads((path / "manifest.json").read_text())
    except (OSError, ValueError):
        return False
    suffix = ".dll" if target.startswith("windows") else ".so"
    required = {"bin/libEGL" + suffix, "bin/libGLESv2" + suffix, "include/EGL/eglext_angle_venture.h", "LICENSE"}
    files = manifest.get("files", {})
    return manifest.get("angle_commit") == COMMIT and manifest.get("target") == target and required <= files.keys() and all(
        (path / name).is_file() and sha(path / name) == digest for name, digest in files.items())


def link(destination: Path, artifact: Path):
    destination.parent.mkdir(parents=True, exist_ok=True)
    if os.path.lexists(destination):
        if destination.resolve() == artifact.resolve():
            return
        if destination.is_symlink():
            destination.unlink()
        elif os.name == "nt" and destination.lstat().st_reparse_tag == stat.IO_REPARSE_TAG_MOUNT_POINT:
            os.rmdir(destination)  # removes only the junction, never its target
        else:
            raise RuntimeError(f"{destination} is a real directory; move it aside first")
    if os.name == "nt":
        subprocess.run(["cmd", "/c", "mklink", "/J", str(destination), str(artifact)], check=True,
                       stdout=subprocess.DEVNULL)
    else:
        destination.symlink_to(artifact, target_is_directory=True)


def install(target: str) -> Path:
    expected = ASSETS[target]
    if not expected:
        sys.exit(f"No pinned venture-angle archive for {target}")
    releases = data_dir() / "dev-cache/angle/releases"
    artifact = releases / f"{COMMIT[:12]}-{target}"
    if not valid(artifact, target):
        releases.mkdir(parents=True, exist_ok=True)
        url = f"https://github.com/{REPO}/releases/download/venture-{COMMIT[:12]}/angle-{target}.tar.gz"
        print(f"Downloading {url}", flush=True)
        with tempfile.TemporaryDirectory(prefix="angle-", dir=releases) as temp:
            archive = Path(temp) / "angle.tar.gz"
            archive.write_bytes(get(url))
            if sha(archive) != expected:
                sys.exit(f"{url}: SHA-256 {sha(archive)} is not the pinned {expected}")
            staged = Path(temp) / "angle"
            with tarfile.open(archive) as tar:
                tar.extractall(staged, filter="data")
            if not valid(staged, target):
                sys.exit(f"{url}: the archive's files do not match its manifest")
            if artifact.exists():
                shutil.rmtree(artifact)
            staged.rename(artifact)
    slot = ROOT / ".deps/angle" / (UPSTREAM + ("-linux-arm64" if target == "linux-arm64" else ""))
    link(slot, artifact)
    print(f"ANGLE {COMMIT[:12]} ({target}): {slot}", flush=True)
    return artifact


def pin(commit: str):
    sums = get(f"https://github.com/{REPO}/releases/download/venture-{commit[:12]}/SHA256SUMS").decode()
    found = dict(reversed(line.split()) for line in sums.splitlines() if line.strip())
    text = Path(__file__).read_text(encoding="utf-8")
    text = re.sub(r'COMMIT = "[0-9a-f]+"', f'COMMIT = "{commit}"', text)
    for target in ASSETS:
        digest = found[f"angle-{target}.tar.gz"]
        text = re.sub(rf'"{target}": "[0-9a-f]*"', f'"{target}": "{digest}"', text)
    Path(__file__).write_text(text, encoding="utf-8", newline="\n")
    print(f"Pinned venture-angle {commit}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--target", choices=("host", *sorted(ASSETS)), default="host")
    parser.add_argument("--pin", metavar="COMMIT", help="pin venture-angle COMMIT's release instead of installing")
    args = parser.parse_args()
    if args.pin:
        return pin(args.pin)
    target = args.target
    if target == "host":
        machine = platform.machine().lower()
        arch = "x64" if machine in ("amd64", "x86_64") else "arm64" if machine in ("arm64", "aarch64") else machine
        target = f"{'windows' if sys.platform == 'win32' else 'linux'}-{arch}"
        if target not in ASSETS:
            sys.exit(f"No Venture ANGLE build for {target}")
    install(target)


if __name__ == "__main__":
    main()
