#!/usr/bin/env python3
"""Move files to and from the zips that go to SignPath for Authenticode signing.

Every signing request is a zip, so the project needs one artifact configuration,
a zip whose .exe and .dll files are signed (docs/WINDOWS_SIGNING.md):

  pack-layout   zip the release layout's own programs (venture*.exe, venture*.dll);
                third-party files (JRE, FFmpeg, ANGLE) keep their own signatures or none
  unpack-layout put the signed programs back and update release-files.json
  pack-file     zip one file (the installer)
  unpack-file   put the signed file back

Unpacking accepts exactly the names that were packed, each a signed PE file.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import os
import subprocess
import zipfile

from build_installer import project_version

MANIFEST = "release-files.json"


def own_programs(layout):
    files = json.loads((layout / MANIFEST).read_text(encoding="utf-8"))["files"]
    names = sorted(n for n in files
                   if PurePosixPath(n).name.lower().startswith("venture") and n.lower().endswith((".exe", ".dll")))
    if not names:
        raise SystemExit("No venture*.exe or venture*.dll in " + str(layout / MANIFEST))
    return names


def check_metadata(root, names):
    """Reject mismatched Windows version resources before submitting a request."""
    script = """
    $ErrorActionPreference = 'Stop'
    foreach ($path in (ConvertFrom-Json $env:VENTURE_SIGN_FILES)) {
        $info = (Get-Item -LiteralPath $path).VersionInfo
        if ($info.ProductName -cne 'Venture' -or
            $info.ProductVersion -cne $env:VENTURE_SIGN_VERSION -or
            $info.FileVersion -cne $env:VENTURE_SIGN_VERSION) {
            throw "Invalid signing metadata for $path ($($info.ProductName), $($info.ProductVersion), $($info.FileVersion))"
        }
        Write-Output "$path - $($info.ProductName) $($info.ProductVersion)"
    }
    """
    files = json.dumps([str((root / name).resolve()) for name in names])
    subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", script], check=True,
                   env=dict(os.environ, VENTURE_SIGN_FILES=files, VENTURE_SIGN_VERSION=project_version()))


def pack(root, names, archive):
    check_metadata(root, names)
    archive.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
        for name in names:
            z.write(root / name, name)
    print(f"{archive}: {len(names)} files")


def signed(data):
    """True for a PE file with a certificate table (the security data directory)."""
    if data[:2] != b"MZ":
        return False
    pe = int.from_bytes(data[0x3C:0x40], "little")
    if data[pe:pe + 4] != b"PE\0\0":
        return False
    optional = pe + 24
    magic = int.from_bytes(data[optional:optional + 2], "little")
    directories = optional + (112 if magic == 0x20B else 96)
    security = directories + 4 * 8
    address, size = (int.from_bytes(data[security + i:security + i + 4], "little") for i in (0, 4))
    return address != 0 and size != 0


def unpack(archive, root, names):
    with zipfile.ZipFile(archive) as z:
        got = sorted(i.filename for i in z.infolist() if not i.is_dir())
        if got != sorted(names):
            raise SystemExit(f"Signed zip holds {got}, expected {sorted(names)}")
        for name in names:
            data = z.read(name)
            if not signed(data):
                raise SystemExit("Not signed: " + name)
            (root / name).write_bytes(data)
    print(f"{root}: {len(names)} signed files back")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("action", choices=["pack-layout", "unpack-layout", "pack-file", "unpack-file"])
    parser.add_argument("target", type=Path, help="the release layout, or the file")
    parser.add_argument("archive", type=Path)
    args = parser.parse_args()
    if args.action.endswith("layout"):
        root, names = args.target, own_programs(args.target)
    else:
        root, names = args.target.parent, [args.target.name]
    if args.action.startswith("pack"):
        pack(root, names, args.archive)
        return
    unpack(args.archive, root, names)
    if args.action == "unpack-layout":
        manifest = root / MANIFEST
        listing = json.loads(manifest.read_text(encoding="utf-8"))
        records = listing["metadata"] if isinstance(listing["files"], list) else listing["files"]
        for name in names:
            data = (root / name).read_bytes()
            records[name] = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        manifest.write_text(json.dumps(listing, indent=2) + "\n")


if __name__ == "__main__":
    main()
