"""Opt-in on-device launch sweep of a local Venture games directory.

VENTURE_HEADSET_SERIAL selects the hardware. VENTURE_HEADSET_LIBRARY points
to the games directory. VENTURE_HEADSET_MODE selects prepare (rewrite only,
the default), install or launch. VENTURE_HEADSET_PACKAGES optionally limits
the run to space-separated packages. Each run writes a new CSV in the host
build tree. Never update, clear or remove a package already on the device.
"""
from __future__ import annotations

import csv
import hashlib
import struct
import zlib
from contextlib import contextmanager
from datetime import datetime
import json
import math
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import time
import zipfile


@contextmanager
def desk_session(shell):
    """Only simulate wearing the device while the test application runs."""
    enabled = os.environ.get("VENTURE_QUEST_DESK_TEST") == "1"
    try:
        if enabled:
            shell("am broadcast -a com.oculus.vrpowermanager.prox_close")
            shell("input keyevent KEYCODE_WAKEUP")
        yield
    finally:
        if enabled:
            shell("am broadcast -a com.oculus.vrpowermanager.prox_far", check=False)
            shell("am broadcast -a com.oculus.vrpowermanager.automation_disable")


def supports_secondary_display():
    return (os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed"
            or os.environ.get("VENTURE_HEADSET_LAUNCHER") in ("1", "installed"))


@contextmanager
def test_display(shell):
    """Optionally request a temporary, separate Android activity surface."""
    if os.environ.get("VENTURE_HEADSET_DISPLAY") != "new":
        yield
        return
    if not supports_secondary_display():
        raise SystemExit("Secondary displays require the launcher or fixed pose test")
    if shell("settings get global overlay_display_devices").strip() != "null":
        raise SystemExit("An Android display simulation is already configured")
    # Some games clip a 1024-square eye buffer to their Android surface.
    # Keep the launcher's logical dimensions while giving fixed XR enough rows.
    spec = ("1920x1080/360,own_content_only" if os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed"
            else "1280x720/240,own_content_only")
    try:
        shell(f"settings put global overlay_display_devices {spec}")
        for _ in range(20):
            displays = shell("cmd display get-displays")
            match = re.search(r'Display id (\d+): DisplayInfo\{"Overlay #1"', displays)
            if match:
                os.environ["VENTURE_HEADSET_DISPLAY"] = match[1]
                yield
                return
            time.sleep(0.25)
        raise SystemExit("Android did not create a test display")
    finally:
        os.environ["VENTURE_HEADSET_DISPLAY"] = "new"
        if shell("settings get global overlay_display_devices").strip() == spec:
            shell("settings delete global overlay_display_devices")


def start_command():
    display = os.environ.get("VENTURE_HEADSET_DISPLAY")
    if display:
        if not display.isdecimal() or not supports_secondary_display():
            raise SystemExit("A secondary display requires the launcher or fixed pose test and a numeric display id")
        return f"am start --display {display}"
    return "am start"


def keep_display_awake(shell):
    if os.environ.get("VENTURE_HEADSET_DISPLAY") and os.environ.get("VENTURE_QUEST_DESK_TEST") != "1":
        shell("input keyevent KEYCODE_WAKEUP")


def verify_runtime(apk: Path):
    """A simulated runtime must never be counted as a physical device test."""
    fixed = os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed"
    with zipfile.ZipFile(apk) as source:
        for name in source.namelist():
            if name.endswith(("/libopenxr_loader.so", "/libvrapi.so")):
                if (b"Venture fixed pose runtime active" in source.read(name)) != fixed:
                    raise SystemExit(f"{name} does not match the requested runtime profile")


OS_LIBRARIES = (b"libossdk.oculus.so", b"libossdk.so", b"libhzos.meta.so", b"libOVRMrcLib.oculus.so",
                b"libripcclient.oculus.so")


def offline_source(apk: Path, folder: Path) -> Path:
    """Redirect optional OS component lookups to absent packages in a temporary test copy."""
    addresses = (b"com.oculus.ovrmonitormetricsservice", b"com.oculus.vrshell",
                 b"com.oculus.systemdriver", b"com.oculus.store", b"com.meta.photo3d",
                 b"com.oculus.systemactivities", b"com.oculus.system_activity",
                 b"com.oculus.avatareditor", b"com.oculus.avatar", b"com.oculus.home",
                 b"com.oculus.horizon", b"com.oculus.scimitar", b"com.oculus.assistant",
                 b"com.oculus.navigator", b"com.oculus.panelapp", b"com.oculus.systemintelligence",
                 b"com.facebook.assistant", b"com.facebook.wearable")
    changes = {}
    with zipfile.ZipFile(apk) as src:
        for name in src.namelist():
            if not (name.endswith("global-metadata.dat") or re.fullmatch(r"classes\d*\.dex", name)
                    or re.fullmatch(r"lib/[^/]+/[^/]+\.so", name)):
                continue
            data = src.read(name)
            old = data
            if (name.endswith("global-metadata.dat") and b"com.oculus.svclib.OVR" in data and
                    not any(b"Lcom/oculus/svclib/OVR;" in src.read(n) for n in src.namelist() if n.endswith(".dex"))):
                data = data.replace(b"com.oculus.svclib.OVR", b"vrx.oculus.svclib.OVR")
            for address in addresses:
                if (address == b"com.oculus.systemactivities" and name.endswith("/libunity.so")
                        and name.removesuffix("libunity.so") + "libvrapi.so" in src.namelist()):
                    # The normal adapter redirects the package query. Only
                    # the adapted copy is installed, after screen() verifies it.
                    continue
                # Change the package namespace, preserving offsets and leaving JNI
                # class descriptors (slash-separated) intact.
                # Keep the sorted DEX string table in its original neighborhood.
                replacement = address[:-1] + b"x" if name.endswith(".dex") else b"vrx" + address[3:]
                data = data.replace(address, replacement)
            if name.endswith(".so"):
                for library in OS_LIBRARIES:
                    data = data.replace(library, b"vrx" + library[3:])
            if data == old:
                continue
            if name.endswith(".dex"):
                if not data.startswith(b"dex\n"):
                    raise ValueError("Unexpected dex format")
                data = data[:12] + hashlib.sha1(data[32:]).digest() + data[32:]
                data = data[:8] + struct.pack("<I", zlib.adler32(data[12:])) + data[12:]
            changes[name] = data
        if not changes:
            return apk
        out = folder / "offline.apk"
        with zipfile.ZipFile(out, "w") as dest:
            for item in src.infolist():
                dest.writestr(item, changes[item.filename] if item.filename in changes else src.read(item))
        return out


def dex_classes(data: bytes) -> set[bytes]:
    """Class descriptors defined in this DEX, excluding external references."""
    if not data.startswith(b"dex\n") or len(data) < 112:
        return set()
    strings, types = struct.unpack_from("<I", data, 60)[0], struct.unpack_from("<I", data, 68)[0]
    count, offset = struct.unpack_from("<II", data, 96)
    def index(pos):
        return struct.unpack_from("<I", data, pos)[0]
    result = set()
    for i in range(count):
        type_id = index(offset + 32 * i)
        string_id = index(types + 4 * type_id)
        pos = index(strings + 4 * string_id)
        while data[pos] & 0x80:
            pos += 1
        result.add(data[pos + 1:data.index(b"\0", pos + 1)])
    return result


def local_dex_package(data: bytes, start: int, packages: set[bytes]) -> bool:
    """Recognize a complete ASCII package string for classes bundled in this APK."""
    end = data.find(b"\0", start, start + 256)
    if start <= 0 or end < 0 or data[start:end] not in packages:
        return False
    # A DEX string_data_item starts with its UTF-16 length (ULEB128).
    # Package names here only contain ASCII. Reject substrings and prefixes.
    size = end - start
    prefix = bytes([size]) if size < 128 else bytes([(size & 127) | 128, size >> 7])
    return data[start-len(prefix):start] == prefix


def local_metadata_classes(data: bytes, classes: set[bytes]) -> set[int]:
    """Offsets of complete IL2CPP string literals naming a class defined in the APK.

    Adjacent literals have no separator. Checking a prefix could accidentally
    count an external service which shares part of a local class name.
    """
    if len(data) < 24 or not classes:
        return set()
    magic, _, table, length, strings, size = struct.unpack_from("<6I", data)
    if magic != 0xFAB11BAF or table < 24 or table + length > len(data):
        return set()
    # Older headers describe each section by (offset, bytes). Newer
    # headers include a count, and can pack adjacent literal offsets.
    packed = False
    if strings < table + length and table >= 32:
        count, strings, size = struct.unpack_from("<3I", data, 16)
        if not count or length not in (count * 4, count * 8):
            return set()
        packed = length == count * 4
    if table + length > strings or strings + size > len(data) or length % (4 if packed else 8):
        return set()
    found = set()

    def consider(index, count):
        if 0 < count <= 512 and index + count <= size:
            start = strings + index
            if data[start:start+count] in classes:
                found.add(start)

    entries = memoryview(data)[table:table+length]
    if packed:
        previous = None
        for (offset,) in struct.iter_unpack("<I", entries):
            if offset > size:
                return set()
            if previous is not None:
                if offset < previous:
                    return set()
                consider(previous, offset - previous)
            previous = offset
        if previous is not None:
            consider(previous, size - previous)
    else:
        for count, index in struct.iter_unpack("<II", entries):
            consider(index, count)
    return found


def package_cache_path(data: bytes, start: int) -> bool:
    """Unity's source paths contain package coordinates, not Android service lookups."""
    return (re.search(rb"(?:^|[\\/])Library[\\/]PackageCache[\\/]$", data[max(0, start-32):start]) is not None
            and re.match(rb"[a-zA-Z0-9_.-]+@[a-zA-Z0-9_.+-]+[\\/]", data[start:start+256]) is not None)


def screen(apk: Path, abi: str, venture: Path) -> str:
    """Conservative screening of code in the test copy, not an Android sandbox."""
    with zipfile.ZipFile(apk) as archive, zipfile.ZipFile(venture) as source:
        libs = f"lib/{abi}/"
        assets = "assets/game/" + libs
        expected = {lib: assets + lib for lib in ("libvrapi.so", "libvrintegrationloader.so", "libovrplatformloader.so",
                                                  "libopenxr_loader.so", "libventure_quest_layer.so")}
        expected["libventure_xr_audit.so"] = assets + "libventure_xr_audit.so"
        expected["libventure_legacy_abi.so"] = assets + "libventure_legacy_abi.so"
        if abi == "arm64-v8a":
            expected["libopenxr_loader.so"] = libs + "libopenxr_loader.so"
            expected["libventure_quest_layer.so"] = "assets/quest_layer/libventure_quest_layer.so"
        names = set(archive.namelist())
        # Venture ships local Java implementations of classes such as
        # com.oculus.os.AnalyticsEvent. Only trust exact copies of these dex files.
        stubs = {source.read(n) for n in source.namelist()
                 if n in ("assets/game/classes.dex", "assets/game/test/audit.dex") or (n.startswith("assets/game/meta/") and n.endswith(".dex"))}
        fixed = os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed"
        if fixed and "assets/game/test/audit.dex" in source.namelist():
            if libs + "libventure_xr_audit.so" not in names:
                return "missing runtime audit library"
            audit = source.read("assets/game/test/audit.dex")
            if not any(archive.read(n) == audit for n in names if re.fullmatch(r"classes\d*\.dex", n)):
                return "missing runtime audit provider"
        telemetry = any(archive.read(n) in stubs and b"UnifiedTelemetryLogger" in archive.read(n)
                        for n in names if n.endswith(".dex"))
        if libs + "libopenxr_loader.so" in names and libs + "libventure_quest_layer.so" not in names:
            return "missing implicit layer"
        if libs + "libopenxr_loader.so" not in names and libs + "libvrapi.so" not in names:
            return "no replaceable XR entry point"
        defined = set()
        if fixed:
            for name in names:
                if re.fullmatch(r"classes\d*\.dex", name):
                    defined.update(dex_classes(archive.read(name)))
        classes = {desc[1:-1].replace(b"/", b".") for desc in defined
                   if desc.startswith((b"Lcom/meta/", b"Lcom/oculus/", b"Lcom/facebook/")) and desc.endswith(b";")}
        packages = {cls.rpartition(b".")[0] for cls in classes}
        for name in names:
            if name.startswith(libs) and name.endswith(".so"):
                lib = name[len(libs):]
                if lib in expected and (expected[lib] not in source.namelist()
                                        or archive.read(name) != source.read(expected[lib])):
                    return f"unexpected {lib}"
                if lib == "libventure_xr_audit.so":
                    continue
                if lib == "libvrapi.so":
                    if b"Test build: minimal OpenXR" not in archive.read(name):
                        return "unrestricted VrApi"
                    continue
                if lib == "libopenxr_loader.so":
                    if b"Venture portable loader" not in archive.read(name):
                        return "unrestricted loader"
                    continue
                if lib in ("libventure_quest_layer.so", "libovrplatformloader.so", "libvrintegrationloader.so"):
                    continue
            elif not (name.endswith(".dex") or name.endswith("global-metadata.dat")):
                continue
            data = archive.read(name)
            if name.endswith(".dex") and data in stubs:
                continue
            if fixed and name.endswith(".so") and any(library in data for library in OS_LIBRARIES):
                return "remaining OS SDK dependency"
            metadata = fixed and name.endswith("global-metadata.dat")
            literals = local_metadata_classes(data, classes) if metadata else set()
            # Android service package names, excluding in-process engine
            # plugins, permission constants and launch intent categories.
            for match in re.finditer(rb"com[./](?:oculus|meta|facebook)[./]([a-zA-Z0-9_]+)", data):
                if fixed:
                    if metadata and (match.start() in literals or package_cache_path(data, match.start())):
                        continue
                    if name.endswith(".dex"):
                        descriptor = re.match(rb"[\w$/]+;", data[match.start():match.start()+512])
                        if descriptor and b"L" + descriptor[0] in defined:
                            continue
                        if local_dex_package(data, match.start(), packages):
                            continue
                    # Generated Android resource classes are local identifiers.
                    if (name.endswith(".dex") and data[match.start()-1:match.start()] == b"L" and
                            re.match(rb"com/meta/xr/(?:\w+/)+R(?:\$\w+)?;", data[match.start():match.start()+180])):
                        continue
                    if name.endswith("/libOVRPlugin.so") and data.startswith(
                            b"com/oculus/systemutils/SystemActivities", match.start()):
                        cls = data[match.start():].split(b"\0", 1)[0]
                        if cls in (b"com/oculus/systemutils/SystemActivities",
                                   b"com/oculus/systemutils/SystemActivitiesReceiver") and (
                                b"L" + cls + b";" in defined):
                            continue
                    if (name.endswith(".dex") and b"com.oculus.assistanx" in data and
                            data.startswith((b"com/oculus/assistant/api/DictationListener;",
                                            b"com/oculus/assistant/api/OculusAssistantDictationSDK;"), match.start())):
                        # Optional voice API types. Their Android service address
                        # has already been changed to an absent package.
                        continue
                    if name.endswith(".dex") and match[1] in (
                            b"ovrmonitormetricsservicx", b"vrshelx", b"systemdrivex", b"storx", b"photo3x",
                            b"systemactivitiex", b"system_activitx", b"avatareditox", b"avatax", b"homx",
                            b"horizox", b"scimitax", b"assistanx", b"navigatox", b"panelapx", b"systemintelligencx", b"wearablx"):
                        continue
                    if name.endswith(".dex") and data.startswith((
                            b"com/oculus/systemutils/", b"com/oculus/vrapi/loader/",
                            b"com.oculus.systemutils", b"com.oculus.vrapi.loader",
                            b"com/oculus/aidl/", b"com.oculus.aidl.OVRServiceInterface",
                            b"com/oculus/svclib/", b"com/oculus/provider/OculusContent",
                            b"com/oculus/appmanager/", b"com/oculus/platform/", b"com.oculus.platform.util.Util",
                            b"com/facebook/androidcompat/", b"com/facebook/sign/lib/",
                            b"com.facebook.auth.login", b"com.facebook.archon.conversion",
                            b"com.facebook.graph.error", b"com.facebook.http.error", b"com.facebook.json"),
                            match.start()):
                        continue
                    if telemetry and data.startswith((b"com/oculus/os/AnalyticsEvent", b"com/oculus/os/UnifiedTelemetryLogger"), match.start()):
                        continue
                    if data.startswith((b"com/oculus/videoplayer/NativeVideoPlayer", b"com/oculus/metrics/",
                                        b"com.oculus.metrics.", b"com/facebook/jni/",
                                        b"com/oculus/ovrmonitormetricsservice/sdk/", b"com.oculus.svclib.OnCompleteListener",
                                        b"com.meta.openxr.feature.", b"com.meta.xr.sdk.", b"com.meta.ovr-metrics\\"), match.start()):
                        continue
                    if name.endswith("global-metadata.dat") and re.match(
                            rb"com\.meta\.xr\.mrutilitykit-[0-9.]+[\\/]package[\\/]", data[match.start():match.start()+90]):
                        continue
                    if name.endswith("libil2cpp.usym.so") and match[1] == b"xr":
                        continue
                if match[1] not in (b"oculusplugin", b"permission", b"intent", b"Integration",
                                    b"utilities", b"vrappframework"):
                    return f"{name} references {match[0].decode()}"
    return ""

def inventory(root: Path):
    for folder in sorted(root.iterdir()):
        if not folder.is_dir():
            continue
        versions = []
        for apk in folder.glob("*/*.apk"):
            version = apk.parent.name.split("-")[0]
            if apk.stem != folder.name or not version.isdecimal():
                continue
            plan = apk.parent / "plan.json"
            files = [plan] if plan.exists() else []
            if files:
                for f in json.loads(plan.read_text(encoding="utf-8"))["files"]:
                    name = f["name"]
                    if (f["kind"] in ("obb", "asset") and name not in ("", ".", "..")
                            and not re.search(r'[\\/:\x00-\x1f]', name)):
                        path = apk.parent / name
                        if path.is_file() and not path.is_symlink():
                            files.append(path)
            else:
                files = list(apk.parent.glob("*.obb"))
            versions.append((int(version), apk, files))
        if versions:
            _, apk, files = max(versions)
            yield apk, files


def frame_report(logs: str) -> tuple[bool, str]:
    """A running process or a single successful submission is not a rendering pass."""
    last = ""
    for line in logs.splitlines():
        vr = re.search(r"Frames submitted=(\d+) xrEndFrame_errors=(\d+)", line)
        xr = re.search(r"frame timing, session \d+ [^:]+: (\d+) frames in ", line)
        if vr or xr:
            last = line.strip()
        if vr and int(vr[1]) >= 300 and int(vr[2]) == 0 or xr and int(xr[1]) >= 100:
            return True, last
    return False, last


def repeated_captures(folder):
    """Flag a static ending for visual review, including black stereo frames."""
    groups = {}
    for path in folder.glob("frame-*-layer-*.png"):
        match = re.fullmatch(r"frame-(\d+)-layer-(.+)\.png", path.name)
        if match:
            groups.setdefault(int(match[1]), {})[match[2]] = path
    if len(groups) < 3:
        return False

    def signature(frame):
        return {name: hashlib.sha256(path.read_bytes()).digest()
                for name, path in groups[frame].items()}

    a, b, c = sorted(groups)[-3:]
    first, second, last = signature(a), signature(b), signature(c)
    if first == second == last:
        return True
    # A moving left eye or menu can hide a frozen right-eye projection.
    if first.keys() == second.keys() == last.keys():
        for eye in ("-eye-0", "-eye-1"):
            layers = [name for name in last if name.endswith(eye)]
            if layers and all(first[name] == second[name] == last[name] for name in layers):
                return True
    return False


def unpaced_window(value, duration):
    """Use only short, bounded measurements within a fixed-pose recording."""
    if not value:
        return None
    if not re.fullmatch(r"[1-9][0-9]{0,3}:[1-9][0-9]{0,3}", value):
        raise ValueError("Expected start:end seconds")
    start, end = map(int, value.split(":"))
    if not (1 <= start < end <= duration - 2 and 2 <= end - start <= 30):
        raise ValueError("Use a 2 to 30 second window inside the recording")
    return start, end


def capture_dimensions(path):
    """Check the PNG header and trailer so an interrupted pull cannot count as proof."""
    if not path.is_file() or path.stat().st_size < 57:
        return None
    with path.open("rb") as stream:
        if stream.read(16) != b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR":
            return None
        width = int.from_bytes(stream.read(4), "big")
        height = int.from_bytes(stream.read(4), "big")
        stream.seek(-12, os.SEEK_END)
        if stream.read() != b"\0\0\0\0IEND\xaeB\x60\x82":
            return None
        return (width, height) if width and height else None


def review_recording(folder, window=None, *, overlay=False):
    """Return timing and any sustained loss of layers. Ignore a partial last line."""
    frames = folder / "frames.jsonl"
    times = []
    unpaced = []
    trailing_empty = 0
    if frames.is_file():
        with frames.open(encoding="utf-8") as stream:
            for line in stream:
                if line.endswith("\n"):
                    frame = json.loads(line)
                    times.append(frame["end_time_ns"])
                    if window and frame.get("paced") == 0:
                        unpaced.append((times[-1], frame.get("layers", 0), len(times)))
                    trailing_empty = trailing_empty + 1 if frame.get("layers") == 0 else 0
    left = list(folder.glob("*-eye-0.png"))
    eyes = len(left)
    if len(times) < 2:
        return f"{eyes} left-eye captures, insufficient timing data", "missing frame recording"

    # An engine can submit thousands of frames with an inaccessible marker
    # or a failed readback. Do not pass a recorded run with no stereo proof.
    captured = any(capture_dimensions(p) and
                   capture_dimensions(p.with_name(p.name.replace("-eye-0.png", "-eye-1.png"))) for p in left)
    intervals = sorted(b - a for a, b in zip(times, times[1:]))
    if intervals[0] <= 0:
        return "invalid frame timestamps", "invalid recording"
    seconds = (times[-1] - times[0]) / 1e9
    p95 = intervals[math.ceil(len(intervals) * 0.95) - 1] / 1e6
    if trailing_empty:
        print(f"Recording ended with {trailing_empty} consecutive empty frames", flush=True)
    # A past stereo counter can stay high forever after a loading screen.
    # Flag five continuous seconds of empty submissions for manual review.
    empty = trailing_empty and times[-1] - times[-trailing_empty] >= 5_000_000_000
    summary = (f"{eyes} left-eye captures, {len(times)} frame records over {seconds:.2f} s, "
               f"{len(intervals) / seconds:.1f} submissions/s, p95 interval {p95:.2f} ms (simulated clock)")
    if window:
        # Use only contiguous frames with layers. Startup, screenshots and
        # deliberate waits for the simulated display are outside this window.
        if (len(unpaced) < 2 or not all(count > 0 for _, count, _ in unpaced) or
                unpaced[-1][2] - unpaced[0][2] != len(unpaced) - 1 or
                unpaced[-1][0] - unpaced[0][0] < (window[1] - window[0]) * 0.9e9):
            return summary, "incomplete unpaced measurement"
        gaps = sorted(b[0] - a[0] for a, b in zip(unpaced, unpaced[1:]))
        elapsed = (unpaced[-1][0] - unpaced[0][0]) / 1e9
        p95 = gaps[math.ceil(len(gaps) * 0.95) - 1] / 1e6
        summary += (f", {len(gaps)} unpaced intervals over {elapsed:.2f} s, "
                    f"{len(gaps) / elapsed:.1f} submissions/s, p95 {p95:.2f} ms (no compositor)")
    if empty:
        return summary, "ended without layers"
    if not captured:
        return summary + ", no complete eye pair", "missing stereo capture"
    if overlay:
        # Check the images the game actually submitted to the runtime. A
        # created swapchain or the game's own menu quad is insufficient.
        panels = [p for p in folder.glob("frame-*-layer-*-quad.png") if capture_dimensions(p) == (960, 80)]
        if len({hashlib.sha256(p.read_bytes()).digest() for p in panels}) < 2:
            return summary, "missing or static performance overlay"
        summary += f", {len(panels)} changing performance panel captures"
    if repeated_captures(folder):
        return summary + ", static output across three captures", "static captures for review"
    return summary, ""


def recording_summary(folder):
    return review_recording(folder)[0]


def test_expansion_name(name, original, installed):
    # Android looks up expansion files by the installed application ID.
    # Only rename conventional main/patch expansion files in the temporary
    # copy. Store plan filenames and all asset data stay untouched.
    if not re.fullmatch(r"[A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)+", original) or installed != original + ".venturetest":
        return None
    match = re.fullmatch(r"(main|patch)\.([0-9]+)\." + re.escape(original) + r"\.obb", name)
    return f"{match[1]}.{match[2]}.{installed}.obb" if match else None


def launch(package, activity, signed, files, install_only, adb, shell, restricted=False, expected_abi="",
           device_folder=None, source_package=None):
    if f"package:{package}" in shell(f"pm list packages -u {package}").splitlines():
        return "existing package", ""
    dest = f"/sdcard/Android/obb/{package}"
    if shell(f"if [ -e {dest} ]; then echo present; fi").strip():
        return "existing OBB directory", ""
    adb("install", "-R", str(signed))
    try:
        if restricted:
            permissions = shell(f"dumpsys package {package}")
            if f"primaryCpuAbi={expected_abi}" not in permissions:
                return "unexpected installed ABI", ""
            online = bool(device_folder and os.environ.get("VENTURE_HEADSET_NETWORK_PACKAGE") ==
                          (source_package or package))
            if ("android.permission.INTERNET" in permissions) != online or "Packages:" not in permissions:
                return "network permission mismatch", ""
            if online:
                print("Ordinary Internet access enabled for this game, fixed XR and service restrictions retained", flush=True)
        if install_only:
            abi = re.search(r"primaryCpuAbi=(\S+)", shell(f"dumpsys package {package}"))
            return "installed", abi.group(1) if abi else "unknown ABI"
        if not activity:
            # Immersive apps may declare MAIN without the 2D LAUNCHER category.
            component = shell(f"cmd package resolve-activity --brief -a android.intent.action.MAIN -p {package}",
                              check=False)
            match = re.search(rf"^{re.escape(package)}/([\w.$]+)$", component, re.MULTILINE)
            if not match:
                return "no main activity", ""
            activity = match[1].replace("$", "\\$")
        if any(f.suffix != ".json" for f in files) and boundary(shell):
            return "installed, boundary prompt before data transfer", ""
        duration = int(os.environ.get("VENTURE_HEADSET_RECORD_SECONDS", "0"))
        window = unpaced_window(os.environ.get("VENTURE_HEADSET_UNPACED"), duration)
        if window and os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") != "fixed":
            raise SystemExit("Unpaced measurements require simulated OpenXR")
        if duration and (not 1 <= duration <= 1800 or os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") != "fixed"):
            raise SystemExit("Recording requires a fixed pose run of 1 to 1800 seconds")
        stage = os.environ.get("VENTURE_HEADSET_STAGE", "")
        if stage and not re.fullmatch(r"/data/local/tmp/venture-[\w-]+", stage):
            raise SystemExit("Invalid staged data directory")
        if files or duration:
            shell(f"mkdir -p {dest}")
            if device_folder:
                # These are the files the launcher downloaded on this headset.
                # Only copy regular files, never follow links or overwrite an existing install.
                shell(f"cp {device_folder}/venture-settings.json {dest}/")
                if os.environ.get("VENTURE_HEADSET_IDENTITY_ONLY") != "1":
                    shell(f'for f in {device_folder}/assets/*; do [ -f "$f" ] || continue; '
                          f'[ ! -L "$f" ] && cp "$f" {dest}/ || exit 1; done')
                    if source_package and source_package != package:
                        for name in shell(f"ls -1 {dest}").splitlines():
                            renamed = test_expansion_name(name, source_package, package)
                            if renamed:
                                shell(f"cd {dest} && test ! -e {renamed} && mv {name} {renamed}")
                                print("Test expansion:", renamed, flush=True)
            for file in files:
                if stage and file.name != "plan.json":
                    source = shlex.quote(f"{stage}/{package}/{file.name}")
                    shell(f'test "$(stat -c %s {source})" = {file.stat().st_size} && cp {source} {dest}/')
                else:
                    adb("push", "-Z", str(file), dest + "/")
        if duration:
            recording = dest + "/venture-test"
            shell(f"mkdir {recording} && touch {recording}/record && chmod 644 {recording}/record")
            if device_folder or os.environ.get("VENTURE_HEADSET_IDENTITY_ONLY") == "1":
                shell(f"touch {recording}/identity")
            if restricted and device_folder:
                if window:
                    shell(f"touch {recording}/unpaced-{window[0]}-{window[1]}")
                    print(f"Unpaced sample: {window[0]} to {window[1]} seconds", flush=True)
                size = os.environ.get("VENTURE_HEADSET_VIEW_SIZE")
                if size:
                    if size not in ("1024", "1280", "1440", "1536", "1680", "1792", "1920", "2048"):
                        raise SystemExit("Unknown simulated eye buffer size")
                    shell(f"touch {recording}/size-{size}")
                    print("Recommended eye size:", size, flush=True)
                rate = os.environ.get("VENTURE_HEADSET_REFRESH_HZ")
                if rate:
                    if rate not in ("60", "72", "80", "90", "120"):
                        raise SystemExit("Unknown simulated display rate")
                    shell(f"touch {recording}/refresh-{rate}")
                    print("Simulated refresh rate:", rate, flush=True)
                for name in ("immediate-focus", "focus-after-frame", "sequential-images", "pico", "tracked-hands"):
                    if os.environ.get("VENTURE_HEADSET_" + name.upper().replace("-", "_")) == "1":
                        shell(f"touch {recording}/{name}")
                        print("Diagnostic mode:", name, flush=True)
                if os.environ.get("VENTURE_HEADSET_PANEL") == "1":
                    shell(f"touch {recording}/surface-diagnostic")
            if os.environ.get("VENTURE_HEADSET_PROBE_PLUGINS") == "1" and restricted and device_folder:
                with zipfile.ZipFile(signed) as game:
                    for plugin in ("OVRPlugin",):
                        if f"lib/{expected_abi}/lib{plugin}.so" in game.namelist():
                            shell(f"touch {recording}/probe-{plugin}")
            if os.environ.get("VENTURE_HEADSET_PLUGIN_STATE") == "1":
                shell(f"touch {recording}/plugin-state")
            route = os.environ.get("VENTURE_HEADSET_INPUT")
            if route:
                adb("push", route, recording + "/input.json")
        with desk_session(shell):
            return record_game(package, activity, dest, adb, shell, restricted, duration, window)
    finally:
        adb("uninstall", package)


def record_game(package, activity, dest, adb, shell, restricted, duration, window, *, launched_at=None, launched_pid=""):
    try:
        status, metrics = observe(package, activity, dest, adb, shell, restricted, duration,
                                  launched_at=launched_at, launched_pid=launched_pid)
    finally:
        if duration:
            output = Path(os.environ.get("VENTURE_HEADSET_OUTPUT", "build/eyes")) / package / datetime.now().strftime("%Y%m%d-%H%M%S")
            output.mkdir(parents=True)
            adb("pull", dest + "/venture-test", str(output))
            print("Evidence:", output, flush=True)
            summary, issue = review_recording(output / "venture-test", window,
                                              overlay=os.environ.get("VENTURE_HEADSET_PERFORMANCE_OVERLAY") == "1")
            print(summary, flush=True)
    if duration and issue and status == "frame submissions":
        status = issue
    return status, metrics


def android_exception_class(log):
    # Messages can contain URLs or arbitrary application data. Keep only
    # the innermost Java exception class, including a nested class name.
    errors = re.findall(r"Caused by: ([A-Za-z_$][\w$.]*(?:Exception|Error))(?=:|\s*$)", log, re.M)
    return errors[-1] if errors else "Android exception"


def startup_failure(log):
    # A game can leave its loading scene rendering indefinitely after a
    # fatal content error. Keep diagnostics independent of the frame count.
    for marker, status in (("the Venture app did not identify this game (error -20005)", "identity rejected"),
                           ("the Venture app did not identify this game", "broker unavailable"),
                           ("Application credentials received without a user: error -20001", "sign-in required"),
                           ("Loading screen failed:", "loading failed"),
                           ("[AuthenticationState] Timedout: True", "game sign-in timed out"),
                           ("[AuthenticationState] EntitlementFailed: True", "entitlement refused"),
                           ("Quit requested", "quit requested"),
                           ("Not being able to initialize the platform is a fatal error", "platform failed"),
                           ("Failed to initialize platform:", "platform initialization error"),
                           ):
        if marker in log:
            return status
    # Per-frame exceptions in Unity Update can leave a welcome screen
    # submitting stereo frames forever. Do not classify one optional plugin
    # miss or one recoverable exception as a startup failure.
    if log.count("NullReferenceException:") >= 30:
        return "repeated Unity null reference"
    return ""


def owns_window(windows, display, package, field):
    current = None
    for line in windows.splitlines():
        match = re.search(r"Display: mDisplayId=(\d+)", line)
        if match:
            current = match[1]
        if current == display and line.strip().startswith(field + "=Window{") and f" {package}/" in line:
            return True
    return False


def launch_markers(xml, profile):
    """Check the actual staged manifest, including the value on the same entry."""
    if profile not in ("pico", "pimax"):
        raise ValueError("Unknown Android launch profile")
    metadata = "pvr.app.type" if profile == "pico" else "com.pimax.vr.application.mode"
    entries = re.split(r"(?m)^\s*E:\s+", xml)
    vr = any(e.startswith("meta-data ") and f'"{metadata}"' in e
             and re.search(r'android:value(?:\(0x[\da-f]+\))?="vr"', e) for e in entries)
    if profile == "pimax":
        return vr
    return vr and all(any(e.startswith("category ") and f'"{name}"' in e for e in entries)
                      for name in ("com.picovr.intent.category.VR",
                                   "org.khronos.openxr.intent.category.IMMERSIVE_HMD"))


def engine_features(apk, abi, xml):
    """Collect engine flags and dependency names only, never user data."""
    for name in sorted(set(re.findall(r'"((?:com[.](?:oculus|samsung|meta|unity3d)|unityplayer|android[.]hardware[.]vr)[.][\w.]+)"', xml))):
        if re.search(r"(?i)vr|oculus|unity|headtracking|psocache|vulkan", name) and not re.search(r"\d{8}", name):
            print("Manifest feature:", name, flush=True)
    if "oculus.software.handtracking" in xml:
        print("Manifest feature: oculus.software.handtracking", flush=True)
    for mode in ("vr_only", "vr_dual"):
        if f'"{mode}"' in xml:
            print("Manifest VR mode:", mode, flush=True)
    for field in ("targetSdkVersion", "minSdkVersion", "extractNativeLibs", "appCategory"):
        match = re.search(r"android:" + field + r"(?:\([^)]*\))?=\(type [^)]*\)(0x[\da-f]+)", xml)
        print("Manifest", field, int(match[1], 16) if match else "default", flush=True)
    with zipfile.ZipFile(apk) as source:
        prefix = "lib/" + abi + "/"
        libs = [n[len(prefix):] for n in source.namelist() if n.startswith(prefix) and n.endswith(".so")]
        print("Game libraries", abi, *sorted(n for n in libs if re.fullmatch(r"[\w+.~-]{1,80}\.so", n)), flush=True)
        if "assets/bin/Data/boot.config" in source.namelist():
            with source.open("assets/bin/Data/boot.config") as config:
                for line in config.read(8192).decode("utf-8", errors="replace").splitlines():
                    if re.fullmatch(r"(?:vr|xr|gfx|android|job|stereo)[\w.-]*=[\w.,-]{1,90}", line):
                        print("Engine flag:", line, flush=True)
        for lib in ("libOVRPlugin.so", "libOculusXRPlugin.so", "libunity.so", "LibRuntimeOptimizer.so"):
            if lib not in libs:
                continue
            data = source.read(prefix + lib)
            traits = (b"com.oculus.intent.category.VR", b"com.samsung.android.vr.application.mode",
                      b"com.oculus.systemactivities", b"vrx.oculus.systemactivities", b"org.venture_emu.venture",
                      b"oculus.hardware.standalone_vr", b"vrx.oculus.systemdriver", b"com.oculus.vrapi.loader",
                      b"android.hardware.vr.headtracking", b"android.hardware.vr.high_performance",
                      b"com.oculus.vr.focusaware", b"vr_dual", b"vr_only", b"hasSystemFeature",
                      b"ro.product.manufacturer", b"ro.product.model", b"ro.product.device",
                      b"ro.build.characteristics", b"ro.hardware", b"android/os/Build",
                      b"com.oculus.supportedDevices", b"libossdk.oculus.so", b"vrxossdk.oculus.so",
                      b"libvrapi.so", b"com.oculus.vrapi", b"oculus.hardware",
                      b"com.oculus.systemdriver", b"org.khronos.openxr.intent.category.IMMERSIVE_HMD")
            print("XR features", lib, *(k.decode() for k in traits if k in data), flush=True)
            if lib != "libunity.so":
                try:
                    from elftools.elf.elffile import ELFFile
                    import io
                    elf = ELFFile(io.BytesIO(data))
                    # Release builds can strip the entire section table.
                    # Android still loads the image using program headers.
                    dynamic = next(elf.iter_segments(type="PT_DYNAMIC"), None)
                    if dynamic is not None:
                        print("Dynamic dependencies", lib,
                              *(d.needed for d in dynamic.iter_tags("DT_NEEDED")), flush=True)
                    symbols = elf.get_section_by_name(".dynsym") or dynamic
                    if symbols is None:
                        continue
                    abi_symbols = sorted(s.name for s in symbols.iter_symbols()
                                         if s["st_shndx"] == "SHN_UNDEF" and s["st_info"]["bind"] != "STB_WEAK" and
                                         s.name.startswith(("__cxa", "__dynamic_cast", "__gxx", "__aeabi", "_Z", "_Unwind")))
                    print("C++ imports", lib, *abi_symbols[:90], flush=True)
                    vr_symbols = sorted(s.name for s in symbols.iter_symbols()
                                        if s["st_shndx"] == "SHN_UNDEF" and s["st_info"]["bind"] != "STB_WEAK" and
                                        re.fullmatch(r"vrapi_[a-zA-Z0-9_]{1,90}", s.name))
                    if vr_symbols:
                        print("VrApi imports", lib, *vr_symbols[:130], flush=True)
                        # Link-time dependencies include APIs that the game
                        # never calls. A single absent strong import can stop
                        # the whole SDK loading before it submits a frame.
                        if "libvrapi.so" in libs:
                            runtime = ELFFile(io.BytesIO(source.read(prefix + "libvrapi.so")))
                            exports = (runtime.get_section_by_name(".dynsym") or
                                       next(runtime.iter_segments(type="PT_DYNAMIC"), None))
                            if exports is not None:
                                defined = {s.name for s in exports.iter_symbols()
                                           if s["st_shndx"] != "SHN_UNDEF" and s["st_info"]["bind"] != "STB_LOCAL"}
                                if missing := sorted(set(vr_symbols) - defined):
                                    print("Missing packaged VrApi symbols", lib, *missing[:130], flush=True)
                except ImportError:
                    pass
            deps = sorted(set(re.findall(rb"(?:lib(?:OVR|vr|oculus|Oculus|openxr)[a-zA-Z0-9_]*\.so)", data)))
            print("XR references", lib, len(data), *(v.decode() for v in deps), flush=True)
        # Report SDK entry points and runtime-package lookups only. Never
        # export game metadata, endpoint strings, IDs or account details.
        for entry in source.infolist():
            if entry.file_size > 384 << 20 or not (
                    entry.filename == prefix + "libil2cpp.so" or entry.filename.endswith("/global-metadata.dat")
                    or re.fullmatch(r"classes\d*\.dex", entry.filename)):
                continue
            data = source.read(entry)
            lookup = (b"ovr_PlatformInitializeAndroid", b"ovr_PlatformInitializeAndroidAsynchronous",
                      b"ovr_UnityInitWrapper", b"ovr_UnityInitWrapperAsynchronous", b"ovr_InitializeWithAccessToken",
                      b"ovr_Entitlement_GetIsViewerEntitled", b"ovr_User_GetLoggedInUser", b"ovr_Platform_IsInitialized",
                      b"Oculus.Platform.Core", b"ovrplatformloader", b"libovrplatform.so", b"libovrplatformloader.so",
                      b"com.oculus.platform", b"com.oculus.horizon", b"vrx.oculus.horizon", b"com.oculus.store",
                      b"com.oculus.intent.category.VR", b"com.oculus.vr.focusaware", b"oculus.hardware.standalone_vr",
                      b"com.oculus.systemactivities", b"vrx.oculus.systemactivities", b"android.hardware.vr.headtracking",
                      b"XR_FB_display_refresh_rate", b"XrDisplaySubsystem", b"HorizonPlatformCore",
                      b"hzplatformclientcore", b"OVRPlugin", b"OculusXRPlugin")
            features = [k.decode() for k in lookup if k in data]
            if features:
                print("SDK references", entry.filename.rsplit("/", 1)[-1], *features, flush=True)


def crash_frames(crashes, package):
    """Only emit stack frames for this package. The crash buffer is shared."""
    active = False
    for line in crashes.splitlines():
        if ">>> " in line or "*** *** ***" in line:
            active = f">>> {package} <<<" in line
        if not active:
            continue
        match = re.search(r"#(\d\d)\s+pc\s+([a-f0-9]+)\s+(?:\S*/)?([\w.+-]+)(?:\s+\(([\w:~.+-]{1,100})\))?", line)
        if match and int(match[1]) < 16:
            yield f"#{match[1]} {match[3]}+0x{match[2]} {match[4] or ''}".rstrip()


def game_connections(dump, package, pid):
    """Inspect a game's service bindings and provider connections, not system-wide home processes."""
    clients = set()
    seen = False
    for line in dump.splitlines():
        if re.search(r"\b" + re.escape(pid) + ":" + re.escape(package) + r"[/}]", line):
            seen = True
        if not any(tag in line for tag in ("ConnectionRecord{", "ContentProviderConnection{",
                                            "ContentProviderRecord{", "ServiceRecord{")):
            continue
        for target in re.findall(r"(?<![\w.])((?:org\.venture_emu|com\.oculus|com\.meta|com\.facebook|"
                                 r"com\.horizonos)\.[\w.]+)/", line):
            if target != package:
                clients.add(target)
    return seen, clients


def record_runtime_audit(adb, pid, launched_at, evidence):
    since = ("-T", launched_at) if re.fullmatch(r"\d+\.\d+", launched_at) else ()
    audit = adb("logcat", "-d", "--pid", pid, *since, "-v", "brief", "VentureAudit:I", "*:S")
    for marker in re.findall(r": (simulated hand tracking (?:active|inactive)|"
                             r"action read (?:left|right) [a-z]+/(?:click|value) [01] [01] [01]|"
                             r"plugin state(?: -?\d+){5}|controller state -?\d+ -?\d+|node state(?: -?\d+){3}|display state(?: -?\d+){4}|panel result \d+|(?:packaged|external|inherited) [Ll]ib[\w.]+\.so|sample \d+|"
                             r"(?:OVRPlugin|OculusXRPlugin) (?:loaded|load error [\w.]+))[ \t]*$", audit, re.M):
        if marker not in evidence:
            print("Runtime audit:", marker, flush=True)
            evidence.add(marker)
        if marker.startswith("external "):
            return marker
    return ""


def observe(package, activity, dest, adb, shell, restricted, duration=0, *, launched_at=None, launched_pid=""):
    probe = os.environ.get("VENTURE_HEADSET_IDENTITY_ONLY") == "1"
    if launched_at is None:
        shell("input keyevent KEYCODE_WAKEUP")
        # Waking a desk-mounted testbed can briefly move window focus to its
        # own setup UI. Let that transition finish before Unity starts, so its
        # loading scene does not get an artificial pause at the first frame.
        if (restricted and os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed"
                and os.environ.get("VENTURE_QUEST_DESK_TEST") == "1"):
            time.sleep(5)
        launched_at = shell("date +%s.%N", check=False).strip()
        command = f"{start_command()} -a android.intent.action.MAIN -n {package}/{activity}"
        shell(command)
    display = os.environ.get("VENTURE_HEADSET_DISPLAY", "")
    focus_test = (os.environ.get("VENTURE_HEADSET_FOCUS_TEST") == "1" and display.isdecimal()
                  and int(display) > 0 and os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed")
    focus_tries = focused_checks = 0
    check_bindings = restricted and duration and (os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed"
                                                   or os.environ.get("VENTURE_HEADSET_REQUIRE_AUDIT") == "1")
    service_checks, next_check = 0, 0
    deadline = time.monotonic() + (duration or 25)
    waiting_for_stereo = duration and bool(os.environ.get("VENTURE_HEADSET_UNPACED"))
    # Android can finish the activity between PackageInstaller's first
    # positive pidof and the first sample, while we verify the APK digest.
    last_pid = launched_pid if launched_pid.isdecimal() else ""
    started = bool(last_pid)
    metrics = ""
    evidence = set()
    failure = ""
    rendered = False
    errors = []
    while time.monotonic() < deadline:
        time.sleep(1)
        keep_display_awake(shell)
        pid = shell(f"pidof -s {package}", check=False).strip()
        if not pid and not started:
            # A native startup crash can precede the very first pidof. The
            # tombstone is logged by crash_dump, outside the game's PID.
            if re.fullmatch(r"\d+\.\d+", launched_at):
                crashes = adb("logcat", "-d", "-b", "crash", "-T", launched_at,
                              "-v", "brief", "DEBUG:F", "*:S", check=False)
                if f">>> {package} <<<" in crashes:
                    early = re.search(r"pid:\s*(\d+),[^\n]*>>> " + re.escape(package) + r" <<<", crashes)
                    if early and restricted:
                        record_runtime_audit(adb, early[1], launched_at, evidence)
                    for frame in crash_frames(crashes, package):
                        print("Crash frame:", frame, flush=True)
                    return "crash", "native crash before first process sample"
            if boundary(shell):
                return "boundary prompt", ""
            continue
        started = True
        if pid.isdecimal() and focus_test and focus_tries < 20:
            # Large titles may need several seconds to create a real window.
            # A newly resumed window may immediately lose focus again.
            # Only tap our own test display until focus is stable.
            focus_tries += 1
            windows = shell("dumpsys window displays")
            if owns_window(windows, display, package, "mCurrentFocus"):
                focused_checks += 1
                focus_test = focused_checks < 5
            else:
                focused_checks = 0
                if owns_window(windows, display, package, "mTopFullscreenOpaqueWindowState"):
                    shell(f"input -d {display} tap 5 5")
        if pid.isdecimal():
            last_pid = pid
        logs = shell(f"cat {dest}/venture/vrapi.log {dest}/venture/questlayer.log {dest}/venture/platform.log 2>/dev/null", check=False)
        if last_pid:
            logs += adb("logcat", "-d", "--pid", last_pid, "-v", "brief", "VentureQuestLayer:I", "Venture:I", "*:S")
            if check_bindings and pid.isdecimal() and time.monotonic() >= next_check:
                seen, clients = game_connections(shell(f"dumpsys activity processes {package}", check=False),
                                                 package, pid)
                if seen:
                    service_checks += 1
                    foreign_services = clients - {"org.venture_emu.venture"}
                    if foreign_services:
                        return "external platform service", ", ".join(sorted(foreign_services))
                    if service_checks == 1 or service_checks % 5 == 0:
                        print("Service audit: no known vendor bindings, sample", service_checks, flush=True)
                next_check = time.monotonic() + 4
            if restricted and duration:
                foreign = record_runtime_audit(adb, last_pid, launched_at, evidence)
                if foreign:
                    return "external XR dependency", foreign
            if "Identity probe verified " in logs and "verified" not in evidence:
                print("Verified package and version, account selected:",
                      f"Identity probe verified {package} account selected" in logs, flush=True)
                evidence.add("verified")
            if probe:
                for state in ("signed out", "account selected"):
                    if f"Identity probe verified {package} {state}" in logs:
                        return "identity verified", state
                if "Identity probe " in logs:
                    return "identity rejected", "Check signer, registration and package version"
            unity = adb("logcat", "-d", "--pid", last_pid, "-v", "brief", "Unity:I", "*:S")
            runtime = adb("logcat", "-d", "--pid", last_pid, "-v", "brief", "OVRPlugin:I", "UE4:I", "*:S")
            if os.environ.get("VENTURE_HEADSET_DIAGNOSTICS") == "1":
                engine = adb("logcat", "-d", "--pid", last_pid, "-v", "brief", "*:I")
                for marker in re.findall(r"Test VrApi (?:init [0-9.]+ api=\d+|enter flags=0x[\da-f]+ display=\w+ context=\w+|GetSystem\w+ \d+ value=-?\d+)|"
                                         r"Test SDK ovr_\w+ nonzero=(?:true|false) ready=(?:true|false)|"
                                         r"Test session state=\d+|Test xrEndFrame [\w]+=-?\d+|Venture Horizon client setup|"
                                         r"\[horizon\] ovr_[A-Za-z_]+ completion status=-?\d+ identity_present=(?:true|false)|"
                                         r"\[AuthenticationState\] (?:Timedout|EntitlementFailed): (?:True|False)|"
                                         r"\[ovrplatform\] (?:[A-Za-z_]+ (?:of \d+ exports implemented|app_id_valid=\w+ app_id_matches=\w+)|"
                                         r"ovr_(?:User_GetLoggedInUser|Entitlement_GetIsViewerEntitled|User_GetUserProof|User_GetAccessToken|"
                                         r"PlatformInitializeAndroid\w*|UnityInitWrapper\w*|AssetFile_\w+) request=\d+ type=0x[\da-f]+(?: error=-\d+)?)",
                                         logs + unity):
                    if marker not in evidence:
                        print("Runtime marker:", marker, flush=True)
                        evidence.add(marker)
                for marker in re.findall(r"(?i:unable to find (?:lib)?(?:[a-z0-9]+(?:plugin|oculus|ovr)[a-z0-9_]*|OVRPlugin))|"
                                         r"Init engine version: [\d.a-z]+|"
                                         r"(?i:unable to (?:load|locate) (?:library |dll )?['\x22]?[\w.]+\.so)|"
                                         r"dlopen failed: (?:library [\x22][\w.]+.so[\x22]|cannot locate symbol [\x22]\w+[\x22])|"
                                         r"(?i:(?:created|initialized|failed|loaded|not supported) [a-z]+ subsystem)|"
                                         r"(?i:\b(?:lib[\w]+\.so|ovrp_\w+|vrapi_\w+) (?:not found|failed|was not loaded))|"
                                         r"(?:[A-Za-z0-9_.]+(?:Exception|Error))(?=: )|"
                                         r"VRDevice [\w.]+|OVRPlugin [\d.]+ \.\.\. [a-z]+|"
                                         r"\[XR\] [\w.-]+ (?:failed|not supported|initialized)|"
                                         r"(?:Unity|XR|VR) (?:subsystem|SDK) [\w.]+", engine):
                    if marker not in evidence and len(marker) < 120:
                        print("Diagnostic marker:", marker, flush=True)
                        evidence.add(marker)
            for marker in re.findall(r"XR_ERROR_[A-Z_]+|XR_SESSION_STATE_[A-Z_]+|"
                                     r"xr(?:EndFrame|BeginFrame|WaitFrame|BeginSession) failed|"
                                     r"VrFocusAcquired|VrFocusLost|APP_CMD_(?:LOST|GAINED)_FOCUS|"
                                     r"OnApplicationPause\((?:true|false)\)", runtime + unity):
                if marker not in evidence:
                    print("Session marker:", marker, flush=True)
                    evidence.add(marker)
            origin = (package.removesuffix(".venturetest")
                      if os.environ.get("VENTURE_HEADSET_ISOLATED_APPLICATION") == "1" else package)
            if f"[ovrplatform] serving {origin} (app " in logs and "identified" not in evidence:
                print("Venture broker identified", origin, flush=True)
                evidence.add("identified")
            if "[ovrplatform] Delivered entitlement success" in logs and "entitled" not in evidence:
                print("Venture delivered entitlement success", flush=True)
                evidence.add("entitled")
            failure = startup_failure(unity + logs) or failure
            for marker in re.findall(r"""(?:DllNotFoundException: (?:Unable to load DLL )?['"]?[\w.]+|"""
                                     r"""ClassNotFoundException: (?:Didn't find class )?["']?[\w.$]+|"""
                                     r"""dlopen failed: library "[\w.]+\.so"|[\w.]+Exception|"""
                                     r"XR_ERROR_[A-Z_]+|Failed to (?:initialize|load|start) [\w.]+|"
                                     r"Unable to load [\w.]+|Application\.Quit|[\w.]+Error\b)", unity):
                if marker not in evidence and len(evidence) < 30:
                    print("Engine marker:", marker[:120], flush=True)
                    evidence.add(marker)
            # Keep only known diagnostic markers. Engine logs may include account data.
            for marker in re.findall(r"(?i)initialization failed error=-200\d\d|"
                                     r"entitlement (?:check )?failed|Platform failed to initialize|"
                                     r"NullReferenceException|UnsatisfiedLinkError|"
                                     r"FileNotFoundException|ClassNotFoundException|"
                                     r"Quit requested|SecurityException|OutOfMemoryError",
                                     unity + logs):
                if marker not in evidence:
                    print("Startup marker:", marker, flush=True)
                    evidence.add(marker)
            crash = adb("logcat", "-d", "-b", "crash", "--pid", last_pid, "-v", "brief", check=False)
            if "FATAL EXCEPTION" in crash or "Fatal signal" in crash:
                if os.environ.get("VENTURE_HEADSET_DIAGNOSTICS") == "1" and re.fullmatch(r"\d+\.\d+", launched_at):
                    for _ in range(5):
                        traces = adb("logcat", "-d", "-b", "crash", "-T", launched_at,
                                     "-v", "brief", "DEBUG:F", "*:S", check=False)
                        frames = list(crash_frames(traces, package))
                        if frames:
                            for frame in frames:
                                print("Crash frame:", frame, flush=True)
                            break
                        time.sleep(0.4)
                cause = next((line for line in crash.splitlines() if "Fatal signal" in line),
                             android_exception_class(crash))
                return "crash", cause[:300]
        if not pid:
            if last_pid.isdecimal() and os.environ.get("VENTURE_HEADSET_DIAGNOSTICS") == "1":
                # Only retain the Android exit classification for this process. Descriptions
                # and traces can contain arbitrary application data.
                exit_info = shell(f"dumpsys activity exit-info {package}", check=False)
                for item in exit_info.split("ApplicationExitInfo #")[1:]:
                    if not re.search(rf"\bpid={last_pid}\b", item):
                        continue
                    reason = re.search(r"\breason=(\d+)(?: \(([A-Z_ ]+)\))?", item)
                    code = re.search(r"\bstatus=(-?\d+)", item)
                    if reason:
                        print("Android exit:", reason[1], reason[2] or "", "status", code[1] if code else "?",
                              flush=True)
                    break
            return failure or "exited", metrics or " ".join(sorted(evidence))[:400]
        for line in logs.splitlines():
            if re.search("Test xr|Test build:|Test swapchain|shim: mapped|Venture portable loader|Venture fixed pose|XR_ERROR_|refused vendor|xrCreateSession|"
                         "xrCreateInstance|xrBeginSession|Frames submitted=", line) and line not in evidence:
                if len(evidence) < 10 or "Test xr" in line or "Test build:" in line or "shim: mapped" in line or "Venture fixed pose runtime active" in line:
                    print(line[:300], flush=True)
                evidence.add(line)
        rendered, metrics = frame_report(logs)
        fixed = os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed"
        stereo = max((int(m[1]) for line in evidence if (m := re.search("Venture fixed pose stereo=([0-9]+)", line))),
                     default=0)
        if fixed:
            # The mock starts route time at rendering. Cold startup, asset
            # loading and platform sign-in can precede that by tens of seconds.
            # Give a timed run one bounded extension on the first stereo frame.
            if stereo and waiting_for_stereo:
                deadline = min(deadline + 120, time.monotonic() + duration)
                waiting_for_stereo = False
            rendered = stereo >= 100
            metrics = f"simulated pose, {stereo} stereo submissions"
        elif stereo or any("Venture fixed pose" in line for line in evidence):
            return "unexpected simulated runtime", ""
        errors = sorted(line for line in evidence if "XR_ERROR_" in line or "refused vendor" in line)
        if errors:
            metrics = (metrics + " " + errors[-1])[:400]
        if rendered and not duration:
            break
    if probe:
        return "identity not verified", failure
    if failure:
        return failure, metrics
    if rendered:
        if check_bindings:
            if not service_checks:
                return "no service audit samples", metrics
            if "packaged libventure_xr_audit.so" not in evidence or not any(
                    entry in evidence for entry in ("packaged libvrapi.so", "packaged libopenxr_loader.so")):
                return "missing library provenance", metrics
        if fixed and os.environ.get("VENTURE_HEADSET_PICO") == "1" and not any(
                "Test xr host pico, input /interaction_profiles/bytedance/pico4_controller" in line for line in evidence):
            return "unverified Pico profile", metrics
        if fixed and os.environ.get("VENTURE_HEADSET_PIMAX") == "1" and not any(
                "Test xr host openxr-1.0, input /interaction_profiles/khr/simple_controller" in line
                for line in evidence):
            return "unverified OpenXR 1.0 surrogate", metrics
        if restricted and not any("Test build:" in line for line in evidence):
            return "unverified XR path", metrics
        if errors:
            return "submitted with errors", metrics
        return "frame submissions", metrics
    if not metrics and evidence:
        metrics = " ".join(sorted(evidence))[:400]
    if boundary(shell):
        return "boundary prompt", metrics
    return ("started" if started else "no process"), metrics


def boundary(shell):
    if os.environ.get("VENTURE_HEADSET_DISPLAY"):
        return False
    return "GuardianDialogActivity" in shell("dumpsys activity activities | grep topResumedActivity", check=False)


def sweep(args, venture_apk, root, adb, shell, sign):
    tool = args.host_build_dir / "bin" / ("venture_adapt_game.exe" if os.name == "nt" else "venture_adapt_game")
    abis = shell("getprop ro.product.cpu.abilist").strip()
    api = shell("getprop ro.build.version.sdk").strip()
    mode = os.environ.get("VENTURE_HEADSET_MODE", "prepare")
    if mode not in ("prepare", "install", "launch"):
        raise SystemExit("Choose prepare, install or launch")
    output = args.host_build_dir / f"headset-{mode}-{datetime.now():%Y%m%d-%H%M%S}.csv"
    print(f"Results: {output}", flush=True)
    pico = os.environ.get("VENTURE_HEADSET_PICO") == "1"
    minor = os.environ.get("VENTURE_HEADSET_XR_MINOR", "1" if pico else "0")
    if os.environ.get("VENTURE_HEADSET_PIMAX") == "1" and (pico or minor != "0"):
        raise SystemExit("Use OpenXR 1.0 alone for the Pimax surrogate")
    if pico and minor != "1":
        raise SystemExit("The Pico mock uses OpenXR 1.1")
    if minor not in ("0", "1"):
        raise SystemExit("Expected OpenXR minor version 0 or 1")
    batch = sorted(inventory(root), key=lambda pair: sum(f.stat().st_size for f in pair[1]))
    selected = os.environ.get("VENTURE_HEADSET_PACKAGES", "").split()
    profile = os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS", "")
    restricted = bool(profile)
    staged = os.environ.get("VENTURE_HEADSET_SIGNED") == "1"
    probe = os.environ.get("VENTURE_HEADSET_IDENTITY_ONLY") == "1"
    if profile == "fixed" and mode == "launch" and not staged:
        raise SystemExit("Launch requires a game signed and registered by the Android launcher")
    if probe and not staged:
        raise SystemExit("Identity probe requires an Android-signed game")
    if probe and not int(os.environ.get("VENTURE_HEADSET_RECORD_SECONDS", "0")):
        raise SystemExit("Identity probe requires a recording duration")
    if staged and (profile != "fixed" or len(selected) != 1 or mode != "launch"):
        raise SystemExit("Staged games require one selected package and fixed-pose launch mode")
    if profile == "fixed" and shell("pm list packages vrx.").strip():
        raise SystemExit("The test package namespace is occupied")
    print(f"Mode {mode}, XR profile {profile or 'normal'}, planner OpenXR 1.{minor}", flush=True)
    if restricted and not selected:
        raise SystemExit("Select a restricted sample with VENTURE_HEADSET_PACKAGES")
    if selected:
        batch = [pair for pair in batch if pair[0].stem in selected]
    if staged and re.fullmatch(r"[\w.]+", selected[0]):
        # A game can have a newer store version on the headset or no PC copy.
        # Compare the full manifest when a matching reference is available.
        folder = "/sdcard/Android/obb/org.venture_emu.venture/venture-test"
        pkg = selected[0]
        metadata = json.loads(shell(f"cat {folder}/plan.json"))
        batch = [pair for pair in batch if pair[0].parent.name.split("-")[0] == str(metadata.get("versionCode"))]
    isolated = os.environ.get("VENTURE_HEADSET_ISOLATED_APPLICATION") == "1"
    if isolated and not staged:
        raise SystemExit("Isolated apps require a staged game signed by Venture")
    if staged and (not batch or isolated) and re.fullmatch(r"[\w.]+", selected[0]):
        try:
            with tempfile.TemporaryDirectory(dir=args.host_build_dir) as temp:
                signed, catalog = Path(temp) / "game.apk", Path(temp) / "plan.json"
                adb("pull", folder + "/game.apk", str(signed))
                adb("pull", folder + "/plan.json", str(catalog))
                plan = json.loads(catalog.read_text(encoding="utf-8"))
                sdk = json.loads((args.build_dir / "test_game/tools.json").read_text(encoding="utf-8"))
                aapt = Path(sdk["build_tools"]) / ("aapt.exe" if os.name == "nt" else "aapt")
                data = subprocess.check_output([aapt, "dump", "badging", signed], encoding="utf-8", errors="replace")
                identity = re.search(r"package: name='([\w.]+)' versionCode='(\d+)'", data)
                activity = re.search(r"launchable-activity: name='([\w.$]+)'", data)
                native = re.search(r"native-code: (.*)", data)
                installed = pkg + ".venturetest" if isolated else pkg
                if (not identity or identity[1] != installed or plan.get("package") != pkg or
                        str(plan.get("versionCode")) != identity[2] or not native):
                    raise SystemExit("Invalid staged package, version or ABI")
                print(f"Verified staged package: {installed} versionCode={identity[2]}", flush=True)
                abi = next((a for a in abis.split(",") if f"'{a}'" in native[1]), "")
                target = "pico" if pico else "pimax" if os.environ.get("VENTURE_HEADSET_PIMAX") == "1" else ""
                diagnostics = os.environ.get("VENTURE_HEADSET_DIAGNOSTICS") == "1"
                if target or diagnostics:
                    xml = subprocess.check_output([aapt, "dump", "xmltree", signed, "AndroidManifest.xml"],
                                                  encoding="utf-8", errors="replace")
                    if target:
                        if not launch_markers(xml, target):
                            raise SystemExit(f"Missing {target} launch markers in the signed test package")
                        print("Verified Android launch markers:", target, flush=True)
                    if diagnostics:
                        engine_features(signed, abi, xml)
                allowed = {"ACCESS_NETWORK_STATE", "VIBRATE", "WAKE_LOCK", "MODIFY_AUDIO_SETTINGS"}
                if os.environ.get("VENTURE_HEADSET_NETWORK_PACKAGE") == pkg:
                    allowed.update({"INTERNET", "ACCESS_WIFI_STATE", "BLUETOOTH",
                                    "BLUETOOTH_ADMIN", "BLUETOOTH_CONNECT"})
                if abi not in ("arm64-v8a", "armeabi-v7a") or any(
                        name not in {"android.permission." + p for p in allowed}
                        for name in re.findall(r"uses-permission[^:]*: name='([^']+)'", data)):
                    raise SystemExit("Unexpected ABI or permissions in staged game")
                if reason := screen(signed, abi, venture_apk):
                    raise SystemExit(reason)
                if isolated:
                    print("Isolated test application:", installed, flush=True)
                if os.environ.get("VENTURE_HEADSET_INSTALL_THROUGH_PLAY") == "1":
                    from tools.android.headset_installer import through_play
                    status, details = through_play(installed, signed, abi, folder, adb, shell)
                else:
                    status, details = launch(installed, activity[1].replace("$", "\\$") if activity else "", signed, [catalog],
                                             False, adb, shell, True, abi, folder, pkg)
                with output.open("x", newline="", encoding="utf-8") as stream:
                    writer = csv.writer(stream)
                    writer.writerow(["package", "version", "ABI", "data bytes", "status", "details"])
                    writer.writerow([installed, identity[2], abi, "", status, details])
                print(status, details, flush=True)
                return int(status not in ("frame submissions", "identity verified"))
        finally:
            # Through Play the original OBBs stay in Venture's private
            # library. Only a standalone ADB staging run has an assets dir.
            shell(f"cd {folder} && rm -f game.apk plan.json venture-settings.json && "
                  "if [ -d assets ]; then rm -f assets/* && rmdir assets; fi && "
                  "cd .. && rmdir venture-test", check=False)
    if not batch:
        raise SystemExit("No matching local games")
    failures = 0
    with output.open("x", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(["package", "version", "ABI", "data bytes", "status", "details"])
        for apk, files in batch:
            pkg = apk.stem
            size = sum(f.stat().st_size for f in files)
            print(pkg, size, flush=True)
            abi = ""
            try:
                with tempfile.TemporaryDirectory(dir=args.host_build_dir) as temp:
                    raw, signed = Path(temp) / "unsigned.apk", Path(temp) / "game.apk"
                    source = offline_source(apk, Path(temp)) if profile == "fixed" else apk
                    result = subprocess.run([tool, source, venture_apk, raw, "--abis", abis, "--api", api, "--xr-minor", minor,
                        *(["--restricted", profile] if restricted else []),
                        "--ext", "XR_KHR_opengl_es_enable:10", "--ext", "XR_KHR_android_create_instance:3"],
                        capture_output=True, text=True, errors="replace")
                    info = dict(re.findall(r"(\w+)=(\S+)", result.stdout))
                    abi = info.get("abi", "")
                    if result.returncode:
                        status, details = "adaptation failed", result.stderr.strip()
                    elif info.get("package") != pkg or not re.fullmatch(r"[\w.]+", pkg):
                        status, details = "identity mismatch", ""
                    elif not re.fullmatch(r"[\w.$]+", info.get("activity", "")):
                        status, details = "no main activity", ""
                    elif restricted and (reason := screen(raw, abi, venture_apk)):
                        status, details = "excluded", reason
                    elif mode == "prepare":
                        status, details = "adapted", info["activity"]
                    else:
                        if staged:
                            folder = "/sdcard/Android/obb/org.venture_emu.venture/venture-test"
                            adb("pull", folder + "/game.apk", str(signed))
                            catalog = Path(temp) / "plan.json"
                            adb("pull", folder + "/plan.json", str(catalog))
                            plan = json.loads(catalog.read_text(encoding="utf-8"))
                            if plan.get("package") != pkg or str(plan.get("versionCode")) != apk.parent.name.split("-")[0]:
                                raise SystemExit("Staged package or version mismatch")
                            if reason := screen(signed, abi, venture_apk):
                                raise SystemExit(reason)
                            with zipfile.ZipFile(raw) as reference, zipfile.ZipFile(signed) as game:
                                if game.read("AndroidManifest.xml") != reference.read("AndroidManifest.xml"):
                                    raise SystemExit("Staged manifest differs from the restricted test plan")
                            files = [catalog]
                            if probe:
                                print("Identity probe only, no expansion files or gameplay assessment", flush=True)
                        else:
                            sign(raw, signed, args.build_dir)
                        status, details = launch(pkg, info["activity"].replace("$", "\\$"), signed, files,
                                                 mode == "install", adb, shell, restricted, abi, folder if staged else None)
            except (SystemExit, subprocess.CalledProcessError) as error:
                status, details = "tool error", str(error)[:400]
            finally:
                if staged:
                    root_dir = "/sdcard/Android/obb/org.venture_emu.venture/venture-test"
                    shell(f"cd {root_dir} && test -f game.apk && test -f plan.json && "
                          "rm -f game.apk plan.json venture-settings.json assets/* && "
                          "rmdir assets && cd .. && rmdir venture-test", check=False)
            writer.writerow([pkg, apk.parent.name, abi, size, status, details])
            if status not in ("adapted", "installed", "frame submissions", "identity verified"):
                failures += 1
            stream.flush()
            print(status, details, flush=True)
            if adb("get-state", check=False).strip() != "device":
                raise SystemExit("Headset disconnected")
    return int(failures != 0)
