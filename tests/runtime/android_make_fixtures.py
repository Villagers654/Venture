"""Generate authored APK/OBB fixtures and independent ZIP read expectations.

python tests/runtime/android_make_fixtures.py build/android-fixtures
"""
import argparse
import ctypes
import json
import os
from pathlib import Path
import random
import struct
import warnings
import zipfile
import zlib


def sparse(file):
    if os.name != "nt":
        return
    import msvcrt
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    ioctl = kernel.DeviceIoControl
    ioctl.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32,
                      ctypes.c_void_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32), ctypes.c_void_p]
    result = ctypes.c_uint32()
    if not ioctl(msvcrt.get_osfhandle(file.fileno()), 0x900C4, None, 0, None, 0, ctypes.byref(result), None):
        raise OSError(ctypes.get_last_error(), "Cannot mark ZIP64 fixture sparse")


def zip64(path):
    # All ZIP64 size/offset sentinels, a real local-header offset above 4 GiB.
    name, data = b"assets/large-offset.bin", b"ZIP64 beyond four GiB"
    local_offset = (1 << 32) + 123
    crc = zlib.crc32(data)
    with path.open("wb") as f:
        sparse(f)
        f.seek(local_offset)
        extra = struct.pack("<HHQQ", 1, 16, len(data), len(data))
        f.write(struct.pack("<IHHHHHIIIHH", 0x04034B50, 45, 0, 0, 0, 0, crc, 0xFFFFFFFF, 0xFFFFFFFF, len(name), len(extra)))
        f.write(name + extra + data)
        cd_offset = f.tell()
        extra = struct.pack("<HHQQQ", 1, 24, len(data), len(data), local_offset)
        f.write(struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 45, 45, 0, 0, 0, 0, crc,
                            0xFFFFFFFF, 0xFFFFFFFF, len(name), len(extra), 0, 0, 0, 0, 0xFFFFFFFF))
        f.write(name + extra)
        cd_size = f.tell() - cd_offset
        zip64_offset = f.tell()
        f.write(struct.pack("<IQHHIIQQQQ", 0x06064B50, 44, 45, 45, 0, 0, 1, 1, cd_size, cd_offset))
        f.write(struct.pack("<IIQI", 0x07064B50, 0, zip64_offset, 1))
        f.write(struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, 0xFFFF, 0xFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0))
    with zipfile.ZipFile(path) as z:
        assert z.read(name.decode()) == data


def deflate_boundary(path, ending="valid"):
    # A stored DEFLATE block uses a 5-byte header. The final empty block
    # therefore starts at the next 64 KiB input refill in the asset reader.
    name = b"assets/boundary.bin"
    data = bytes(i % 251 for i in range(65536 - 5))
    crc = zlib.crc32(data)
    header = struct.pack("<BHH", 0, len(data), len(data) ^ 0xffff)
    last = struct.pack("<BHH", 1, 0, 0xffff)
    endings = {"valid": last, "truncated": last[:-1], "trailing": last + b"x",
               "overflow": struct.pack("<BHH", 1, 1, 0xfffe) + b"x"}
    payload = header + (data[:777] if ending == "short" else data + endings[ending])
    fields = (8, 0, 0, crc, len(payload), len(data), len(name), 0)
    with path.open("wb") as f:
        f.write(struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, 0, *fields))
        f.write(name + payload)
        offset = f.tell()
        f.write(struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, 0, *fields, 0, 0, 0, 0, 0))
        f.write(name)
        f.write(struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, 1, 1, f.tell() - offset, offset, 0))
    if ending == "valid":
        with zipfile.ZipFile(path) as z:
            assert z.read(name.decode()) == data


def oracle(path):
    with zipfile.ZipFile(path) as z:
        entries = [i for i in z.infolist() if not i.is_dir()]
        result = {"path": str(path.resolve()), "entries": [
            {"name": i.filename, "size": i.file_size, "compressed": i.compress_type != 0}
            for i in entries]}
        selected = entries if path.name == "test.apk" else sorted(
            (i for i in entries if i.compress_type == 0 or i.file_size < 1024 * 1024),
            key=lambda i: i.file_size, reverse=True)[:4]
        samples = []
        for entry in selected:
            with z.open(entry) as stream:
                # Deliberately seek backwards too. zipfile is an independent oracle.
                for pos in [0, max(0, entry.file_size - 127), entry.file_size // 2, 11, 0]:
                    pos = min(pos, entry.file_size)
                    stream.seek(pos)
                    data = stream.read(127)
                    samples.append({"name": entry.filename, "offset": pos, "hex": data.hex()})
        result["samples"] = samples
        return result


def unflagged_utf8(path):
    # Android APKs in the wild use UTF-8 asset names even with bit 11 clear.
    # zipfile's default CP437 decoding is not an oracle for those name bytes.
    name, data = "assets/norwegianbokm\u00e5l.txt", b"unflagged UTF-8 asset"
    with zipfile.ZipFile(path, "w") as z:
        z.writestr(name, data)
    raw = bytearray(path.read_bytes())
    central = raw.index(b"PK\x01\x02")
    for offset in (6, central + 8):
        assert struct.unpack_from("<H", raw, offset)[0] == 0x800
        struct.pack_into("<H", raw, offset, 0)
    path.write_bytes(raw)
    return {"path": str(path.resolve()),
            "entries": [{"name": name, "size": len(data), "compressed": False}],
            "samples": [{"name": name, "offset": 0, "hex": data.hex()}]}


def checkpoint_assets(out):
    # Large enough to exceed the full replay limit. The block index and
    # phase changes detect a resume at either the wrong block or byte.
    path = out / "checkpoint.apk"
    body = bytes((i * 17 + (i >> 10) * 31) & 255 for i in range(65536))
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as z:
        with z.open("assets/blocks.bin", "w") as f:
            for i in range(1072):
                f.write(struct.pack("<I", i) + body[4:])
            f.write(struct.pack("<I", 1072) + body[4:517])
    damaged = bytearray(path.read_bytes())
    with zipfile.ZipFile(path) as z:
        damaged[z.start_dir + 16] ^= 1
    (out / "checkpoint-crc.apk").write_bytes(damaged)


def indexed_assets(out):
    with zipfile.ZipFile(out / "indexed.apk", "w") as z:
        z.writestr("assets/names/", b"")
        # ZIP64 adds an extra field only to the local header for a small file.
        with z.open("assets/names/File", "w", force_zip64=True) as f:
            f.write(b"first")
        z.writestr("assets/names/file", b"lower", compress_type=zipfile.ZIP_DEFLATED)
        with warnings.catch_warnings():
            warnings.filterwarnings("ignore", message="Duplicate name", category=UserWarning)
            z.writestr("assets/names/File", b"second")
        z.writestr("assets/names/File/child", b"nested")
        z.writestr("assets/names/empty/", b"")
        for i in range(256):
            z.writestr(f"assets/batch/{i}", str(i).encode())

    # A single damaged local header leaves the central directory readable.
    data = bytearray((out / "indexed.apk").read_bytes())
    with zipfile.ZipFile(out / "indexed.apk") as z:
        data[z.getinfo("assets/names/file").header_offset] = 0
    (out / "bad-local.apk").write_bytes(data)

    # A late expansion large enough to grow the name index. Only explicit
    # mounts should see this file, including its shadowed APK name.
    with zipfile.ZipFile(out / "catalog.obb", "w") as z:
        z.writestr("assets/names/File", b"expansion")
        z.writestr("assets/scenes/empty/", b"")
        for i in reversed(range(400)):
            z.writestr(f"assets/scenes/{i:03}/image.bin", str(i).encode())

    # Exercise both sides of the importer's short forward-skip limit.
    with zipfile.ZipFile(out / "zip-gaps.apk", "w") as z:
        for n in (15, 255, 256, 257, 410):
            entry = zipfile.ZipInfo("x" * (n - 8))
            entry.extra = struct.pack("<HHI", 0xCAFE, 4, n)
            z.writestr(entry, bytes([n % 251]) * (n + 2),
                       compress_type=zipfile.ZIP_DEFLATED if n % 2 else zipfile.ZIP_STORED)

    # Keep these expansions isolated from the other automatic mount tests.
    sibling = out / "expansions"
    sibling.mkdir(exist_ok=True)
    with zipfile.ZipFile(sibling / "base.apk", "w") as z:
        z.writestr("assets/levels/base", b"apk")
    with zipfile.ZipFile(sibling / "main.1.test.obb", "w") as z:
        z.writestr("assets/levels/same", b"main")
        z.writestr("assets/levels/both/child", b"child")
    broken = sibling / "patch.2.test.obb"
    with zipfile.ZipFile(broken, "w") as z:
        z.writestr("assets/levels/rejected", b"not mounted")
        z.writestr("assets/levels/ghost/", b"")
        z.writestr("assets/levels/last", b"bad")
    data = bytearray(broken.read_bytes())
    # Reject only the last central record, after a file and directory.
    data[data.rindex(b"PK\x01\x02")] = 0
    broken.write_bytes(data)
    with zipfile.ZipFile(sibling / "patch.3.test.obb", "w") as z:
        z.writestr("assets/levels/same", b"patch")
        z.writestr("assets/levels/both", b"file")
        z.writestr("assets/levels/both/", b"")
        z.writestr("assets/levels/empty/", b"")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    rng = random.Random(1234)
    with zipfile.ZipFile(out / "test.apk", "w") as z:
        for name, data, method in [
            ("assets/plain.bin", bytes(range(256)) * 1024, 0),
            ("assets/deflated.bin", b"Hello Venture!\x00" * 10000, 8),
            ("assets/random.bin", rng.randbytes(262143), 8),
            ("assets/empty.bin", b"", 8),
            ("assets/sub/nested.txt", b"nested", 0),
            ("assets/empty-directory/", b"", 0),
            ("assets/日本語.txt", b"utf8", 8),
            ("res/raw/test.txt", b"resource", 0),
        ]:
            z.writestr(name, data, compress_type=method)
    with zipfile.ZipFile(out / "asset-paths.apk", "w") as z:
        for length in (246, 247, 248, 249, 250, 2046):
            z.writestr("assets/" + "s" * length + "/x", bytes([length % 256]))
    with zipfile.ZipFile(out / "main.test.obb", "w") as z:
        z.writestr("assets/obb.txt", b"expansion")
        z.writestr("assets/plain.bin", b"must not override APK")
    with zipfile.ZipFile(out / "unity-extraction.apk", "w") as z:
        z.writestr("assets/bin/Data/Managed/Metadata/global-metadata.dat", b"synthetic metadata" * 8192)
        z.writestr("assets/bin/Data/Managed/Resources/test.dll-resources.dat", b"synthetic resources")
    zip64(out / "zip64.apk")
    deflate_boundary(out / "deflate-boundary.apk")
    for ending in ("short", "truncated", "trailing", "overflow"):
        deflate_boundary(out / f"deflate-{ending}.apk", ending)
    checkpoint_assets(out)
    indexed_assets(out)
    broken = bytearray((out / "test.apk").read_bytes())
    with zipfile.ZipFile(out / "test.apk") as z:
        i = z.getinfo("assets/deflated.bin")
        # CRC corruption is caught when the stream reaches its end.
        start = broken.find(b"PK\x01\x02")
        while broken[start + 46:start + 46 + len(i.filename)] != i.filename.encode():
            start = broken.find(b"PK\x01\x02", start + 4)
        broken[start + 16] ^= 1
    (out / "bad-crc.apk").write_bytes(broken)
    (out / "truncated.apk").write_bytes(broken[:-7])
    synthetic = [oracle(out / "test.apk"), oracle(out / "zip64.apk"),
                 unflagged_utf8(out / "unflagged-utf8.apk")]
    (out / "synthetic.json").write_text(json.dumps(synthetic), encoding="utf-8")
    print("Generated authored ZIP, unflagged UTF-8 and ZIP64 expectations")


if __name__ == "__main__":
    main()
