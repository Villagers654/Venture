"""Inspect VPC6 groups and exercise reopen, damaged payload and tail recovery."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def directories(data):
    """Yield each group offset, first payload offset and descriptor list."""
    assert data[:4] == b"VPC6", data[:4]
    offset = 4
    while offset < len(data):
        descriptor, size, _ = struct.unpack_from("<QII", data, offset)
        body = offset + 16
        assert body + size <= len(data)
        if descriptor in (2**64 - 1, 2**64 - 2):  # dictionary and explored marks
            offset = body + size
            continue
        assert descriptor == 2**64 - 3 and size >= 24 and size % 12 == 0
        entries = list(struct.iter_unpack("<QI", data[body:body + size]))
        start = body + size
        end = start
        for i, (_, distance) in enumerate(entries):
            at = body + 12 * i + distance
            if i == 0:
                assert at == start
            else:
                assert end + 8 < at <= len(data)
            end = at
        yield offset, start, [key for key, _ in entries[:-1]]
        offset = end


def run(binary, directory, phase):
    env = dict(os.environ, VENTURE_JIT_PTC_DIR=str(directory), VENTURE_TEST_INDEX_PHASE=phase)
    subprocess.run([binary, "--test-case=portable index replay", "--no-skip=true"], env=env, check=True)


def main(binary):
    with tempfile.TemporaryDirectory(prefix="venture-index-") as tmp:
        directory = Path(tmp)
        run(binary, directory, "write")
        cache, = directory.glob("*.vpc")
        run(binary, directory, "read")
        data = cache.read_bytes()
        groups = list(directories(data))
        count = 524288 if os.environ.get("VENTURE_TEST_LARGE_INDEX") == "1" else 65536
        assert sum(len(keys) for _, _, keys in groups) == count + 1  # one replacement
        index_bytes = sum(start - offset for offset, start, _ in groups)
        assert index_bytes < len(data) // 8
        print(f"index file_bytes={len(data)} directory_bytes={index_bytes} groups={len(groups)}", flush=True)

        last, start, keys = groups[-1]
        assert keys == [0x6200000000000000]
        # A complete directory with a damaged payload fails on demand.
        with cache.open("r+b") as f:
            f.seek(-1, os.SEEK_END)
            f.write(bytes([data[-1] ^ 1]))
        run(binary, directory, "damaged")

        # Cut the header, directory or last payload, and corrupt a directory
        # entry. Only the final group may be lost. Each reopen writes a new
        # replacement, which must remain readable on the next launch.
        damaged = bytearray(data[last:])
        damaged[16] ^= 1
        for tail in (data[last:last + 8], data[last:start - 1], data[last:-1], damaged):
            with cache.open("r+b") as f:
                f.seek(last)
                f.write(tail)
                f.truncate()
            run(binary, directory, "torn")
            run(binary, directory, "read")


if __name__ == "__main__":
    workloads = {"--writer": ("writer", "written"), "--pressure": ("pressure", "drained"),
                 "--lookup": ("lookup", "reopen")}
    if len(sys.argv) == 3 and sys.argv[2] in workloads:
        phases = workloads[sys.argv[2]]
        with tempfile.TemporaryDirectory(prefix="venture-writer-") as tmp:
            for phase in phases:
                run(sys.argv[1], Path(tmp), phase)
    else:
        main(sys.argv[1])
