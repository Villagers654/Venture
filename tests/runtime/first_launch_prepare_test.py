#!/usr/bin/env python3
"""venture-runtime --prepare on a fixture install: a first launch's one-time work
(native libraries, Java conversion, translated code) is done without running the
game, recorded in prepared.json, and a second pass finds nothing left to do.

  first_launch_prepare_test.py --runtime <venture-runtime> --cc <clang>
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zipfile


def records(vpc: Path):
    from portable_index_test import directories
    return [key for _, _, keys in directories(vpc.read_bytes()) for key in keys]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--cc", required=True)
    parser.add_argument("--no-portable-blocks", action="store_true")
    args = parser.parse_args()
    java = args.runtime.parent / "java"
    exe = ".exe" if os.name == "nt" else ""
    with tempfile.TemporaryDirectory(prefix="venture-prepare-") as temp:
        root = Path(temp)
        # Java: one class, converted to classes.dex with the bundled tools.
        source = root / "Fixture.java"
        source.write_text("package com.venture.fixture;\npublic final class Fixture { public static int answer() { return 42; } }\n")
        subprocess.run([str(java / "jdk/bin" / ("javac" + exe)), "--release", "8", "-d", str(root), str(source)], check=True)
        with zipfile.ZipFile(root / "source.jar", "w") as jar:
            jar.write(root / "com/venture/fixture/Fixture.class", "com/venture/fixture/Fixture.class")
        subprocess.run([str(java / "jdk/bin" / ("java" + exe)), "-cp", str(java / "dex2jar/lib/*"), "com.android.dx.command.Main",
                        "--dex", "--output=" + str(root / "classes.dex"), str(root / "source.jar")], check=True)
        # Native: a freestanding ARM64 library with unwind tables, so its functions are known.
        (root / "fixture.c").write_text("""
int leaf(int x) { return x * 3 + 1; }
int __attribute__((noinline)) middle(int x) { return x > 10 ? leaf(x) : leaf(x + 7) - 2; }
int entry(int x) { int total = 0; for (int i = 0; i < x; ++i) total += middle(i); return total; }
""" + "".join(f"int startup_{n}(int x) {{ return x + {n}; }}\n" for n in range(512)))
        subprocess.run([args.cc, "--target=aarch64-linux-android23", "-fuse-ld=lld", "-shared", "-nostdlib", "-O1",
                        "-fno-stack-protector", "-funwind-tables", "-Wl,--eh-frame-hdr,-e,leaf", str(root / "fixture.c"),
                        "-o", str(root / "libfixture.so")], check=True)
        install = root / "games/com.venture.fixture/1"
        install.mkdir(parents=True)
        with zipfile.ZipFile(install / "base.apk", "w") as apk:
            apk.write(root / "classes.dex", "classes.dex")
            apk.writestr("AndroidManifest.xml", struct.pack("<II", 0x00080003, 8))
            apk.write(root / "libfixture.so", "lib/arm64-v8a/libfixture.so")
        (install / "plan.json").write_text(json.dumps({"package": "com.venture.fixture", "versionCode": 1,
                                                       "files": [{"kind": "apk", "name": "base.apk"}]}))
        env = {k: v for k, v in os.environ.items() if not k.startswith("VENTURE_")}
        env.update(VENTURE_DATA_DIR=str(root / "data"), VENTURE_JIT_AOT_WORKERS="2")
        cache = install / ".venture-cache/runtime"
        old_cache = root / "data/cache/com.venture.fixture/1"
        old_cache.mkdir(parents=True)
        (old_cache / "existing").write_bytes(b"old cache")

        def prepare(name, mode="--prepare", *extra, **options):
            log = root / f"{name}.log"
            run = subprocess.run([str(args.runtime), "--game", str(install), "--package", "com.venture.fixture",
                                  "--account", "local", mode, "--log", str(log), *extra],
                                 env={**env, **options}, capture_output=True, text=True, timeout=600)
            text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
            assert run.returncode == 0, (run.returncode, run.stdout, run.stderr, text)
            stamp = json.loads((cache / "prepared.json").read_text())
            if "translation_s" in stamp:
                print(f"PREP case={name} ms={stamp['translation_s'] * 1000:.3f} blocks={stamp['translated_blocks']}", flush=True)
            return stamp, text

        stamp, log = prepare("cold")
        assert stamp["complete"] is True, (stamp, log)
        assert stamp["runtime"], stamp
        assert (cache / "existing").read_bytes() == b"old cache" and not old_cache.exists()
        parts = ("cache", "code_cache", "external-data/cache", "volumes/data/cache")
        assert all((cache.parent / "users/local" / part).is_dir() for part in parts)
        saves = root / "data/data/users/local/com.venture.fixture"
        assert (saves / "files").is_dir() and not any((saves / part).exists() for part in parts)
        assert (cache / "lib/arm64-v8a/libfixture.so").read_bytes() == (root / "libfixture.so").read_bytes()
        assert list((cache / "java").rglob("*.jar")), "no converted Java"
        assert not (cache / "prepare.pid").exists(), "the preparation left its process id behind"
        blocks = [r for vpc in (cache / "jit-blocks").glob("*.vpc") for r in records(vpc)]
        # The arm64 backend has no persistent block format (cpu/jit_backend.h).
        if args.no_portable_blocks:
            assert "translated_blocks" not in stamp and not blocks, (stamp, log)
            stamp, log = prepare("warm")
            assert stamp["complete"] is True and "translated_blocks" not in stamp, (stamp, log)
            assert not list((cache / "jit-blocks").glob("*.vpc")), stamp
            assert not (cache / "prepare.pid").exists()
            print("Cold and warm preparation without a portable block cache: PASS", flush=True)
        else:
            # Each function's entry, and the blocks it branches and returns to.
            assert stamp["translated_blocks"] >= 3 and len(blocks) >= stamp["translated_blocks"], (stamp, len(blocks), log)
            print(f"Cold preparation: {stamp['translated_blocks']} blocks, Java and libraries: PASS", flush=True)
            stamp, log = prepare("warm")
            assert stamp["complete"] is True and stamp["translated_blocks"] == 0, (stamp, log)
            print("Second preparation translates nothing again: PASS", flush=True)

        # A direct runtime invocation follows the same folder setting as the launcher.
        custom = root / "Venture files"
        (root / "data/settings.json").write_text(json.dumps({"cacheDirectory": str(custom)}))
        cache = custom / ".venture-cache/com.venture.fixture/1/runtime"
        stamp, log = prepare("custom")
        assert stamp["complete"] is True and (cache.parent / "users/local/cache").is_dir(), (stamp, log)
        assert list((cache / "java").rglob("*.jar"))
        assert (cache / "lib/arm64-v8a/libfixture.so").is_file()
        assert not old_cache.exists()

        # Cold-start tools point at the real install with an isolated profile.
        env["VENTURE_ISOLATED_GAME_CACHE"] = "1"
        cache = root / "data/.venture-cache/com.venture.fixture/1/runtime"
        stamp, log = prepare("isolated")
        assert stamp["complete"] is True, (stamp, log)
        assert not (cache / "existing").exists()
        print("Custom and isolated game caches: PASS", flush=True)

        if args.no_portable_blocks:
            # Custom and isolated preparations also use the native backend.
            assert "translated_blocks" not in stamp and not list((cache / "jit-blocks").glob("*.vpc")), stamp
            return

        # Limit the number of explored blocks across workers. A partial
        # preparation must leave successors available on the next run.
        for vpc in (cache / "jit-blocks").glob("*.vpc"):
            vpc.unlink()
        short, log = prepare("limit", VENTURE_PREPARE_BLOCKS="64", VENTURE_JIT_AOT_WORKERS="4")
        assert short["complete"] and short["translated_blocks"] == 64, (short, log)
        limited = [r for vpc in (cache / "jit-blocks").glob("*.vpc") for r in records(vpc)]
        assert len(set(limited)) == short["translated_blocks"]
        rest, log = prepare("unlimited")
        assert rest["complete"] and rest["translated_blocks"] + len(limited) == len(set(blocks)), (rest, log)
        finished = [r for vpc in (cache / "jit-blocks").glob("*.vpc") for r in records(vpc)]
        assert set(finished) == set(blocks), (len(finished), len(blocks))

        # Simulate an upgrade: preserve only an observed subset of the fixture
        # as VHL1, with duplicate and stale entries. The fixture's ELF entry
        # (leaf) is its first function. The cache stores relocated descriptors.
        image = (root / "libfixture.so").read_bytes()
        first = struct.unpack_from("<Q", image, 24)[0]
        base = min(blocks) - first
        assert base % 4096 == 0
        startup = sorted(set(blocks))[::2][:256]
        assert len(startup) == 256
        digest = hashlib.sha256(image[:65536] + image[max(65536, len(image) - 65536):]).hexdigest()
        key = f"libfixture.so:{len(image)}:{digest[:32]}".encode()
        hints = cache / "jit-block-lists"
        hints.mkdir(exist_ok=True)
        rows = [(0, pc - base, 0) for pc in startup] + [(0, first, 0), (0, len(image) * 100, 0)]
        (hints / "Main-64.vhl").write_bytes(
            struct.pack("<4sII", b"VHL1", 1, len(key)) + key + struct.pack("<I", len(rows)) +
            b"".join(struct.pack("<IQQ", *row) for row in rows))
        for vpc in (cache / "jit-blocks").glob("*.vpc"):
            vpc.unlink()
        # An already closed launcher requests cancellation at the first check.
        # Keep the mode in the unfinished stamp and release the cache lock.
        with subprocess.Popen([sys.executable, "-c", "pass"]) as launcher:
            launcher.wait()
            stopped, log = prepare("stopped", "--refresh-code", "--parent-pid", str(launcher.pid))
        assert stopped["refresh"] and not stopped["complete"] and "java_s" not in stopped, (stopped, log)
        assert not (cache / "prepare.pid").exists()
        assert not any(records(vpc) for vpc in (cache / "jit-blocks").glob("*.vpc"))
        # A short idle window, then resume. No basis for exploring successors
        # or marking the library explored, and no JVM work on either pass.
        partial, log = prepare("partial", "--refresh-code", VENTURE_PREPARE_BLOCKS="64")
        assert partial["translated_blocks"] == partial["hints"] == 64 and "java_s" not in partial, (partial, log)
        refreshed, log = prepare("resume", "--refresh-code")
        assert refreshed["complete"] and refreshed["refresh"] and "java_s" not in refreshed, (refreshed, log)
        assert refreshed["hints"] == 256 and refreshed["cached_blocks"] == 64, (refreshed, log)
        assert refreshed["translated_blocks"] == 192, (refreshed, log)
        rebuilt = [r for vpc in (cache / "jit-blocks").glob("*.vpc") for r in records(vpc)]
        assert sorted(rebuilt) == startup, (len(rebuilt), log)
        same, log = prepare("repeat", "--refresh-code")
        assert same["cached_blocks"] == 256 and same["translated_blocks"] == 0, (same, log)
        rest, log = prepare("remainder")
        assert rest["translated_blocks"] == len(set(blocks)) - 256, (rest, len(set(blocks)), log)
        print(f"Upgrade: 256 cold misses -> 0, resume reused 64, full scan translated {rest['translated_blocks']} more. "
              f"Refresh translation {1000 * (partial['translation_s'] + refreshed['translation_s']):.1f} ms, "
              f"repeat {1000 * same['translation_s']:.1f} ms", flush=True)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
