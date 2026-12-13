"""Obtain only the armeabi-v7a GNU runtime objects used by pre-libc++ players.

Google's archived Android NDK r17c contains these Android target objects.
The host-independent byte ranges are the DEFLATE streams of the pinned ZIP
members. Verify every decompressed file before publishing it to the build.
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import sys
from urllib.request import Request, urlopen
import zlib

ARCHIVE = "https://dl.google.com/android/repository/android-ndk-r17c-windows-x86_64.zip"
# sources/cxx-stl/gnu-libstdc++/4.9/libs/armeabi-v7a/libsupc++.a
# toolchains/arm-linux-androideabi-4.9/prebuilt/windows-x86_64/lib/gcc/arm-linux-androideabi/4.9.x/armv7-a/libgcc.a
# Both components carry the same NOTICE.
MEMBERS = (
    ("libsupc++.a", 249107904, 317830, 1085252, "74b92324be67d9ca5c02513014752e93c02acba87bf237d92aea161586c1a8e1"),
    ("libgcc.a", 526476433, 438851, 6128718, "76638e7e5937d4000af8c89bde28bb202d51e317e20395aed080601eb673fb11"),
    ("NOTICE", 230320801, 6830, 18002, "231f7edcc7352d7734a96eef0b8030f77982678c516876fcb81e25b32d68564c"),
    ("COPYING.RUNTIME", 512261906, 1486, 3324, "9d6b43ce4d8de0c878bf16b54d8e7a10d9bd42b75178153e3af6a815bdc90f74"),
    ("COPYING3", 483239422, 12112, 35147, "8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903"),
)


def obtain(directory: Path, member: tuple) -> None:
    name, offset, length, size, digest = member
    dest = directory / name
    if dest.is_file() and dest.stat().st_size == size and hashlib.sha256(dest.read_bytes()).hexdigest() == digest:
        return
    archive = os.environ.get("VENTURE_NDK_R17C_ZIP")
    if archive:
        with Path(archive).open("rb") as source:
            source.seek(offset)
            data = source.read(length)
    else:
        request = Request(ARCHIVE, headers={"Range": f"bytes={offset}-{offset + length - 1}"})
        with urlopen(request, timeout=90) as source:
            if source.status != 206:
                raise ValueError("Expected an HTTP byte range from the Android NDK archive")
            data = source.read(length + 1)
    unpack = zlib.decompressobj(-15)
    raw = unpack.decompress(data, size + 1)
    if (len(data) != length or not unpack.eof or unpack.unused_data or len(raw) != size
            or hashlib.sha256(raw).hexdigest() != digest):
        raise ValueError(f"Android r17c {name} did not match the pinned SHA-256")
    temp = dest.with_suffix(".part")
    temp.write_bytes(raw)
    temp.replace(dest)


if __name__ == "__main__":
    output = Path(sys.argv[1])
    output.mkdir(parents=True, exist_ok=True)
    for item in MEMBERS:
        obtain(output, item)
