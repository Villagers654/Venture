#!/usr/bin/env python3
"""Package the real build and test shipping boundaries and scanner rejection."""
import importlib.util
import hashlib
import json
import os
from pathlib import Path
import sys
import zipfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("package_release", ROOT / "tools/package_release.py")
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)
# Keep each layout private and remove it on success or a Python exception.
# Resolve the parent and verify the created target before recursive cleanup.
layout_parent = Path(sys.argv[sys.argv.index("--build") + 1]).resolve()
layout_temp = tempfile.TemporaryDirectory(prefix="release-layout-test-", dir=layout_parent)
layout_target = (Path(layout_temp.name) / "layout").resolve()
assert layout_target != layout_parent and layout_target.is_relative_to(layout_parent)
sys.argv += ["--output", str(layout_target)]
release.main()
layout = Path(sys.argv[-1])
manifest = json.loads((layout / "release-files.json").read_text())
assert manifest["files"] == list(manifest["metadata"]), "installed updaters require an array of paths"
files = set(manifest["files"])
actual = {p.relative_to(layout).as_posix() for p in layout.rglob("*") if p.is_file()}
assert actual == files | {"release-files.json"}
# jlink links legal notices on POSIX; the shipped layout must contain no links.
assert not any(p.is_symlink() for p in layout.rglob("*"))
assert "java/jdk/legal/java.logging/LICENSE" in files or os.name == "nt"
expected = {"venture.exe", "venture-cli.exe", "venture-runtime.exe", "libEGL.dll", "libGLESv2.dll"} if os.name == "nt" else {"venture", "venture-cli", "venture-runtime", "libEGL.so", "libGLESv2.so"}
if os.name == "nt":
    expected |= {"eye-scale-titles.json", "steam-portraits.json"}
expected |= {"venture-framework.jar", "venture-java-bridge.jar", "LICENSE", "release-files.json"}
expected |= {"avutil-60.dll", "swresample-6.dll", "avcodec-62.dll", "avformat-62.dll", "swscale-9.dll"} if os.name == "nt" else {
    "libavutil.so.60", "libswresample.so.6", "libavcodec.so.62", "libavformat.so.62", "libswscale.so.9", "libsqlite3.so.0"}
# Android 2D apps' framework ships where the build made it (x86_64 hosts).
layoutlib = (layout_parent / "bin/venture-framework-2d.jar").is_file()
if layoutlib:
    expected |= {"venture-framework-2d.jar", "layoutlib.json", "android-2d-index.txt"}
assert {p for p in actual if "/" not in p} == expected
directories = {"java", "licenses"}
if layoutlib:
    # layoutlib is its own release file, downloaded the first time a 2D app needs it.
    component = json.loads((layout / "layoutlib.json").read_text())
    archive = layout.parent / component["url"].rsplit("/", 1)[1]
    assert component["url"] == f"{release.RELEASES}/{release.release_tag()}/{archive.name}"
    assert component["size"] == archive.stat().st_size
    assert component["sha256"] == hashlib.sha256(archive.read_bytes()).hexdigest()
    with zipfile.ZipFile(archive) as packed:
        names = set(packed.namelist())
    assert {"layoutlib/layoutlib.jar", "layoutlib/framework-res.apk", "layoutlib/build.prop", "layoutlib/LICENSE"} <= names
    assert any(p.startswith("layoutlib/licenses/") for p in names)
assert {p.split("/")[0] for p in actual if "/" in p} == directories
assert not any(Path(p).suffix in (".pdb", ".cpp", ".py", ".h", ".a", ".lib") for p in files)
assert not any("mock" in p.lower() or "test" in p.lower() for p in files if not p.startswith("java/jdk/legal/"))
assert "java/jdk/lib/modules" in files
assert "java/dex/classes/ready" in files
assert ("java/agent/venture-jvmti-agent.dll" if os.name == "nt" else
        "java/agent/venture-jvmti-agent.so") in files
assert "java/jdk/bin/javac.exe" not in files and "java/jdk/bin/javac" not in files
# The shipped JRE carries JDK 21's SunEC: without it HTTPS offers no ECDHE and Google,
# Firebase and most CDNs refuse the handshake (issue 168). Dev runs use the full JDK.
jre_modules = next(l for l in (layout / "java/jdk/release").read_text().splitlines() if l.startswith("MODULES="))
# 4XVR's SMB transport resolves java.rmi.UnmarshalException (issue 197).
assert {"jdk.crypto.ec", "java.rmi"} <= set(jre_modules.split('"')[1].split()), jre_modules
import subprocess
try:
    security = subprocess.run([str(layout / "java/jdk/bin" / ("java.exe" if os.name == "nt" else "java")),
                               "-XshowSettings:security:all", "-version"], capture_output=True, text=True, timeout=60)
except OSError:  # a cross-built JRE for another architecture
    security = None
if security is not None:
    assert "Provider name: SunEC" in security.stdout + security.stderr, security.stdout + security.stderr
    assert "TLS_ECDHE_" in security.stdout + security.stderr, "the shipped JRE enables no ECDHE suite"
assert (layout / "LICENSE").read_bytes() == (ROOT / "LICENSE").read_bytes()
assert (layout / "licenses/venture/MIT.txt").read_bytes() == (ROOT / "LICENSES/MIT.txt").read_bytes()
assert (layout / "licenses/ffmpeg/LGPL-2.1.txt").read_bytes() == (ROOT / "LICENSES/LGPL-2.1.txt").read_bytes()
media_recipe=json.loads((layout / "licenses/ffmpeg/venture-ffmpeg.json").read_text())
from tools.ffmpeg.build_ffmpeg import COMPONENTS, LOCK
assert set(media_recipe["components"]) == COMPONENTS
for notice in ("dav1d.txt", "nv-codec-headers.txt"):
    assert (layout / "licenses/ffmpeg" / notice).read_bytes() == (ROOT / "LICENSES" / notice).read_bytes()
# The source is a release asset (licenses/ffmpeg/SOURCE.txt names it and its hash).
assert media_recipe["recipe"]["version"] == LOCK["version"]
archive = LOCK["strip"] + ".tar.xz"
assert not (layout / "licenses/ffmpeg" / archive).exists()
source_note = (layout / "licenses/ffmpeg/SOURCE.txt").read_text()
assert LOCK["sha256"] in source_note and f"Venture-source-{archive}" in source_note
patch = layout / "licenses/ffmpeg/video-decode.patch"
assert media_recipe["source_patches"] == [patch.name] and patch.name in source_note
assert hashlib.sha256(patch.read_bytes()).hexdigest() == LOCK["video_decode_patch"]["patch_sha256"]
assert (layout / "licenses/venture/0BSD.txt").read_bytes() == (ROOT / "LICENSES/0BSD.txt").read_bytes()
assert (layout / "licenses/xbyak/COPYRIGHT").read_bytes() == (ROOT / "src/jit/xbyak/COPYRIGHT").read_bytes()
for component in ("fmt", "mcl", "robin_map"):
    assert (layout / "licenses" / component / "LICENSE").is_file()
probes = Path(tempfile.mkdtemp(prefix="release-scan-", dir=layout.parent))
probe = probes / "scan-probe"
try:
    for value, encoding in ((str(ROOT), "utf-8"), (str(ROOT), "utf-16le"),
                            ("D:/build/foreign/source.cpp", "utf-8"),
                            ("D:/build/foreign/source.cpp", "utf-16le")):
        probe.write_bytes(value.encode(encoding))
        try:
            release.scan(probes, [str(ROOT)])
        except RuntimeError:
            pass
        else:
            raise AssertionError("Path scanner accepted a build-tree path")
finally:
    probe.unlink(missing_ok=True)

archive_probe = probes / "scan-probe.jar"
try:
    with zipfile.ZipFile(archive_probe, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("payload", str(ROOT))
    try:
        release.scan(probes, [str(ROOT)])
    except RuntimeError:
        pass
    else:
        raise AssertionError("Path scanner accepted a compressed build-tree path")
finally:
    archive_probe.unlink(missing_ok=True)

if os.name == "nt":
    # Remapping must preserve the image size, imports/exports, and all offsets;
    # a suffix-pooled pointer still sees the identical source basename.
    import struct
    image = bytearray(512)
    image[:2] = b"MZ"
    struct.pack_into("<I", image, 0x3c, 64)
    struct.pack_into("<H", image, 70, 1)
    struct.pack_into("<H", image, 84, 0)
    image[88:96] = b".rdata\0\0"
    struct.pack_into("<II", image, 104, 256, 128)
    source = b"/home/first/llvm/libcxxabi/src/private_typeinfo.cpp\0"
    image[160:160 + len(source)] = source
    probe = probes / "remap-probe.exe"
    try:
        probe.write_bytes(image)
        release.remap_pe_source_names(probe)
        after = probe.read_bytes()
        prefix = source.rfind(b"/") + 1
        assert len(after) == len(image)
        assert after[:160] == image[:160]
        assert after[160 + prefix:] == image[160 + prefix:]
        assert after[160:160 + prefix].startswith(b"source/")
        release.scan(probes, [])
    finally:
        probe.unlink(missing_ok=True)

probe = probes / "scan-identity-probe"
try:
    # Host names are whole tokens; account names are whole tokens in path/login
    # context. Third-party words containing or equal to them are not identity.
    for encoding in ("utf-8", "utf-16le"):
        probe.write_bytes("roses\0Primrose\0Rose garden\0orions\0".encode(encoding))
        release.scan(probes, [], ["rose"], ["orion"])
        for value in ("/srv/rose/x", "rose@host", "CORP\\ROSE\0", "built on Orion."):
            probe.write_bytes(value.encode(encoding))
            try:
                release.scan(probes, [], ["rose"], ["orion"])
            except RuntimeError:
                pass
            else:
                raise AssertionError("Identity scanner accepted " + value)
finally:
    probe.unlink(missing_ok=True)

probe = probes / "scan-uri-probe"
try:
    for encoding in ("utf-8", "utf-16le"):
        probe.write_bytes("https://example.org/source/file.cpp\0file:/%s\0".encode(encoding))
        release.scan(probes, [])
finally:
    probe.unlink(missing_ok=True)

if os.name == "nt":
    image = bytearray(1024)
    image[:2] = b"MZ"
    struct.pack_into("<I", image, 0x3c, 64)
    struct.pack_into("<H", image, 70, 1)
    struct.pack_into("<H", image, 84, 240)
    struct.pack_into("<H", image, 88, 0x20b)
    struct.pack_into("<II", image, 248, 0x2000, 56)
    image[328:336] = b".rdata\0\0"
    struct.pack_into("<IIII", image, 336, 512, 0x2000, 512, 512)
    codeview = b"RSDS" + bytes(20) + b"D:/build/component/debug.pdb\0"
    struct.pack_into("<IIII", image, 524, 2, len(codeview), 0x2058, 600)
    image[600:600 + len(codeview)] = codeview
    struct.pack_into("<IIII", image, 552, 20, 4, 0x20a8, 680)
    image[680:684] = b"\x01\x00\x00\x00"
    probe = probes / "debug-probe.exe"
    try:
        probe.write_bytes(image)
        release.remap_pe_source_names(probe)
        after = probe.read_bytes()
        assert len(after) == len(image)
        assert after[:512] == image[:512]
        assert after[512:540] == bytes(28)
        assert after[540:568] == image[540:568]
        assert after[600:600 + len(codeview)] == bytes(len(codeview))
        assert after[680:684] == image[680:684]
        release.scan(probes, [])
    finally:
        probe.unlink(missing_ok=True)

def rejected(*args, **kwargs):
    try:
        release.scan(probes, *args, **kwargs)
    except RuntimeError as error:
        return str(error)
    return None


probe = probes / "scan-whole-path-probe"
try:
    for encoding in ("utf-8", "utf-16le"):
        # Whole paths only: a sibling folder or a nested same-named folder is not this one.
        probe.write_bytes("C:\\srv\\venture-wt\\x\0deps/fetch/sdl3-src/src/x.c\0".encode(encoding))
        assert rejected(["C:\\srv\\venture", "/src"]) is None
        probe.write_bytes("built in C:/srv/venture/out\0".encode(encoding))
        error = rejected(["C:\\srv\\venture"])
        assert error and "c:/srv/venture" in error, error  # the error shows what matched
    # A POSIX path is not also searched in a backslash form (\root is a registry key).
    probe.write_bytes(b"HKEY_CLASSES_ROOT\\root\\cimv2\0")
    assert rejected(["/root"]) is None
finally:
    probe.unlink(missing_ok=True)

# Generic account and host names are never identities.
saved = {name: os.environ.get(name) for name in ("USERNAME", "USER", "LOGNAME", "COMPUTERNAME")}
try:
    for name in saved:
        os.environ[name] = "runner"
    _, users, hosts = release.identity()
    assert "runner" not in users and "runner" not in hosts
finally:
    for name, value in saved.items():
        if value is None:
            os.environ.pop(name, None)
        else:
            os.environ[name] = value

# Third-party files shipped as received: another machine's build paths are
# theirs, this machine's are still rejected.
notice = probes / "licenses" / "upstream" / "LICENSE"
notice.parent.mkdir(parents=True)
try:
    notice.write_bytes(b"Built on /home/upstream-builder/project/ and D:/build/upstream/\0")
    assert rejected([str(ROOT)]) is None
    notice.write_bytes(str(ROOT).encode())
    assert rejected([str(ROOT)])
    (probes / "ours.bin").write_bytes(b"/home/upstream-builder/project/\0")
    assert rejected([])
finally:
    (probes / "ours.bin").unlink(missing_ok=True)
    notice.unlink(missing_ok=True)
    notice.parent.rmdir()
    notice.parent.parent.rmdir()

probes.rmdir()
print("Shipping boundaries, ASCII/UTF-16/JAR scanner and PE path remapping passed")
