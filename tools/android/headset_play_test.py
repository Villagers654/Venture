#!/usr/bin/env python3
"""Play on an Android headset or on the local emulator.

With --hardware and VENTURE_HEADSET_SERIAL, adapt on the PC using a minimal
OpenXR 1.0 + GLES profile, install only fresh test packages and run against
the actual headset runtime. The Platform broker is not installed by this
test. For a local library instead of the fixtures see headset_sweep.py.

Emulator test
(docs/design/native-headsets.md, section 8): Venture imports a small
Quest-style test game, adapts it for the device, signs it with the game key,
installs it through PackageInstaller and starts it. The game then loads
Venture's Platform loader and VrApi and calls into them.

  headset_play_test.py [--build-dir build/windows-android-arm64] [--abi ABI ...]

Needs the emulator running (tools/android/local_emulator.py start) and the
APK tree built with the test games:

  py -3 tools/worktree_build.py --build-dir build/windows-android-arm64 build venture_test_game_apks

The test runs the arm64-v8a game, and the armeabi-v7a game when the device
lists armeabi-v7a among its 32-bit ABIs (ro.product.cpu.abilist32). Without
that ABI, playing the 32-bit game must fail with the message for a CPU with
no 32-bit mode.

Venture takes its arguments from /data/local/tmp/venture-args, one per line,
when adb's shell user owns the file. The test games and the runtime
description go to /data/local/tmp/venture: from Android 11 on, the shell
cannot use Venture's external files folder.

The emulator has no OpenXR runtime, so --smoke-headset makes the probe report
an OpenXR 1.0 runtime with OpenGL ES. Set VENTURE_HEADSET_PICO=1 to test
the PICO launch tags and OpenXR 1.1 profile. The game's vrapi_Initialize then fails
cleanly, because no runtime answers. The test clears Venture's data first, so
it runs only on an emulator.

--direct is for an emulator image that runs a 32-bit game but not the Venture
app: the API 30 image (local_emulator.py --api 30), whose ARM translation is
the only one Google ships with armeabi-v7a, cannot run the arm64 launcher. Each
game is adapted on the PC instead, by venture_adapt_game (tests/android,
built in the PC tree) with the code Play runs, for the device's ABIs, signed
with the development key, installed with adb and started; the game checks are
the same, without the Venture app's part or the debug report.

For each game the test drives the launcher's smoke options: --smoke-import
then --smoke-play. First, the arm64 test leaves the independently signed
fixture installed and checks that Play refuses to replace it. For the fresh
install it taps Install in the system's confirmation, then checks:
- the game is installed for the expected ABI;
- its own native process reads main, patch and overflow expansions by Android's installed name;
- Android build-tools verify the signature on the installed test APK;
- Venture identifies the game during synchronous SDK startup, both from
  Play and with the launcher process stopped, and the OpenXR loader
  discovers Venture's layer before and after engine init;
- the game's log lines show Venture's libraries answering;
- the game's own Venture logs are in Android/obb/<package>/venture;
- a debug report (--smoke-debug-report log, written to logcat) shows the
  headset check, the game's plan and install state, and both logs.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time
from collections.abc import Callable
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.android.local_emulator import adb as adb_run  # noqa: E402

VENTURE = "org.venture_emu.venture"
FILES = "/data/local/tmp/venture"
ARGS = "/data/local/tmp/venture-args"
SUFFIX = {"arm64-v8a": "a64", "armeabi-v7a": "a32"}
NO_A32 = "this headset's CPU has no 32-bit mode"
# The emulator has no OpenXR runtime; the probe reports this one instead
# (--smoke-headset), an OpenXR 1.0 runtime with OpenGL ES, as many headsets'.
RUNTIME = ('{"runtime": "Emulated OpenXR runtime 1.0.0", "api_minor": 0, '
           '"extensions": {"XR_KHR_opengl_es_enable": 10, "XR_KHR_android_create_instance": 3}}')


def runtime_profile(fixed: bool) -> dict:
    """Match the planner to the input and graphics paths of the Android test runtime."""
    profile = json.loads(RUNTIME)
    if fixed:
        if model := os.environ.get("VENTURE_HEADSET_GUEST_MODEL"):
            if model not in ("quest", "quest2", "questpro", "quest3"):
                raise ValueError("Unknown game headset setting")
            profile["guestHeadset"] = model
        extensions = profile["extensions"]
        extensions.update({"XR_KHR_vulkan_enable": 1, "XR_KHR_vulkan_enable2": 1,
                           "XR_EXT_local_floor": 1})
        if os.environ.get("VENTURE_HEADSET_TRACKED_HANDS") == "1":
            extensions["XR_EXT_hand_tracking"] = 1
        pico = os.environ.get("VENTURE_HEADSET_PICO") == "1"
        pimax = os.environ.get("VENTURE_HEADSET_PIMAX") == "1"
        if pico and pimax:
            raise ValueError("Select one headset profile")
        if pimax:
            # Only the Android launch metadata is specific to Pimax. Use a
            # conservative OpenXR 1.0 host until the device has been probed.
            profile.update(headset="pimax", runtime="OpenXR 1.0 surrogate (Pimax launch metadata)")
        if pico:
            profile.update(runtime="Emulated OpenXR runtime 1.1.0 (PICO controller)", api_minor=1,
                           headset="pico")
            extensions["XR_BD_controller_interaction"] = 1
    return profile


def adb(*args: str, check: bool = True) -> str:
    result = adb_run(*args)
    # A Windows ADB server restart can briefly leave the local socket
    # unavailable. Only retry a failure to reach the server, before any
    # command could have been sent to the headset. Never repeat a failed
    # shell command, an interrupted install, or a lost device connection.
    if (result.returncode and not result.stdout and
            re.search(r"(?m)^error: cannot connect to daemon at tcp:\d+:", result.stderr)):
        time.sleep(1)
        result = adb_run(*args)
    if check and result.returncode:
        sys.exit(f"headset_play_test: adb {' '.join(args)} failed: {result.stderr.strip() or result.stdout.strip()}")
    return result.stdout


def shell(command: str, check: bool = True) -> str:
    return adb("shell", command, check=check)


def launch_log() -> Callable[[], str]:
    """Read just this run, even on a busy emulator where clearing logcat fails."""
    since = shell("date +%s.%N").strip()
    return lambda: adb("logcat", "-d", "-v", "brief", "-T", since)


def wait_for(what: str, test, seconds: float, step: float = 2.0):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = test()
        if value:
            return value
        time.sleep(step)
    sys.exit(f"headset_play_test: timed out waiting for {what}")


def run_venture(arguments: list[str]) -> Callable[[], str]:
    shell(f"am force-stop {VENTURE}")
    lines = "\\n".join(arguments)
    shell(f"printf '{lines}\\n' > {ARGS} && chmod 644 {ARGS}")
    logcat = launch_log()
    shell(f"am start -n {VENTURE}/.VentureActivity")
    return logcat


def tap_install() -> bool:
    """Taps Install (or Update) in the system's install confirmation, if shown."""
    dump = shell("uiautomator dump /sdcard/venture-ui.xml >/dev/null && cat /sdcard/venture-ui.xml", check=False)
    for node in re.finditer(r"<node [^>]*>", dump):
        text = node.group(0)
        label = re.search(r' text="([^"]*)"', text)
        if not label or label.group(1).upper() not in ("INSTALL", "UPDATE"):
            continue
        bounds = re.search(r'bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"', text)
        if not bounds or 'clickable="true"' not in text:
            continue
        x1, y1, x2, y2 = map(int, bounds.groups())
        shell(f"input tap {(x1 + x2) // 2} {(y1 + y2) // 2}")
        return True
    return False


def game_checks(abi: str, package: str, log: str) -> list[str]:
    """The installed game's ABI, its log lines and its Venture logs."""
    problems: list[str] = []
    game = [line for line in log.splitlines() if "VentureTestGame" in line]
    installed_abi = re.search(r"primaryCpuAbi=(\S+)", shell(f"dumpsys package {package}", check=False))
    if not installed_abi:
        return [f"{abi}: not installed; the log ends with:\n" + "\n".join(log.splitlines()[-30:])]
    if installed_abi.group(1) != abi:
        problems.append(f"{abi}: installed for {installed_abi.group(1)}")
    if not any(f"done {abi}" in line for line in game):
        problems.append(f"{abi}: the game did not finish its calls; its log:\n" + "\n".join(game))
    for needed in ("platform: loaded, ovr_PlatformInitializeAndroid found", "platform: ovr_PlatformInitializeAndroid returned",
                   "vrapi: loaded, version", "vrapi: startup event preserved", "vrapi: vrapi_Initialize returned"):
        if not any(needed in line for line in game):
            problems.append(f"{abi}: no '{needed}' in the game's log")
    # From Android 11 on the shell may not list the OBB folder; the debug
    # report shows the logs either way.
    listing = shell(f"ls /sdcard/Android/obb/{package}/venture 2>&1", check=False)
    if "Permission denied" not in listing:
        for name in ("platform.log", "vrapi.log"):
            if name not in listing.split():
                problems.append(f"{abi}: no {name} in the game's OBB folder (found: {listing.strip() or 'nothing'})")
    for line in game:
        print(f"  {line}")
    return problems


def sign(unsigned: Path, signed: Path, build_dir: Path) -> None:
    """Signs a game adapted on the PC with the development key, as the APK
    build signs (tools/android/build_apk.py)."""
    from tools.android.build_apk import exe, signing_key
    tools = json.loads((build_dir / "test_game" / "tools.json").read_text())
    java_bin = Path(tools["java_home"]) / "bin"
    store, password, alias = signing_key(argparse.Namespace(keystore=None), java_bin)
    subprocess.run([str(exe(java_bin, "java")), "-jar", str(Path(tools["build_tools"]) / "lib" / "apksigner.jar"),
                    "sign", "--ks", str(store), "--ks-pass", "env:VENTURE_APK_SIGN_PASS", "--ks-key-alias", alias,
                    "--out", str(signed), str(unsigned)],
                   env={**os.environ, "VENTURE_APK_SIGN_PASS": password}, check=True)


def launcher_check(apk: Path, args) -> int:
    """Exercise the Android launcher's sign-in initiation, store install or import."""
    from tools.android.headset_sweep import desk_session, keep_display_awake, start_command, test_display, verify_runtime
    profile = os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS", "")
    stage = profile == "fixed" and bool(os.environ.get("VENTURE_HEADSET_PREPARE"))
    via_play = os.environ.get("VENTURE_HEADSET_INSTALL_THROUGH_PLAY") == "1"
    if via_play and not (stage and os.environ.get("VENTURE_HEADSET_STORE_ID")
                         and os.environ.get("VENTURE_HEADSET_PREPARE") == os.environ.get("VENTURE_HEADSET_NETWORK_PACKAGE")):
        sys.exit("Full Play tests need a signed-in store game")
    download = profile == "fixed" and bool(os.environ.get("VENTURE_HEADSET_INSTALL"))
    if (profile and not (stage or download)) or os.environ.get("VENTURE_HEADSET_LIBRARY"):
        sys.exit("Use a normal launcher, or a fixed-pose build for signed game staging")
    verify_runtime(apk)
    reuse = os.environ.get("VENTURE_HEADSET_LAUNCHER") == "installed"
    if reuse:
        base = next((p[8:] for p in shell(f"pm path {VENTURE}").splitlines()
                     if p.startswith("package:/data/app/") and p.endswith("/base.apk")), None)
        if not base or shell(f"sha256sum {shlex.quote(base)}").split()[:1] != [hashlib.sha256(apk.read_bytes()).hexdigest()]:
            sys.exit("Installed launcher does not match the test APK")
        if shell(f"pidof {VENTURE}", check=False).strip():
            sys.exit("Venture is already running")
    elif f"package:{VENTURE}" in shell(f"pm list packages -u {VENTURE}").splitlines():
        sys.exit("Venture already installed, leaving it unchanged")
    if shell(f"if [ -e {ARGS} ]; then echo present; fi").strip():
        sys.exit("An existing Venture command line is present")
    if not reuse:
        adb("install", "-R", str(apk))
        print("Installed Venture. Leaving the launcher installed for interactive sign-in.", flush=True)
    local = os.environ.get("VENTURE_HEADSET_IMPORT", "")
    app = os.environ.get("VENTURE_HEADSET_INSTALL", "")
    prepare = os.environ.get("VENTURE_HEADSET_PREPARE", "")
    library_check = os.environ.get("VENTURE_HEADSET_CHECK_ART") == "1"
    if sum(map(bool, (local, app, prepare, library_check))) > 1:
        sys.exit("Choose one launcher operation")
    if local and not re.fullmatch(r"/data/local/tmp/venture-[\w-]+/[a-zA-Z0-9_]+(?:\.[a-zA-Z0-9_]+)+", local):
        sys.exit("Expected a staged package directory")
    if app and not re.fullmatch(r"[0-9]+(?:@[0-9]+)?", app):
        sys.exit("Expected a numeric app ID and optional @binary ID")
    options, success, failed, timeout = "--smoke-auth", "Meta's sign-in link:", "Sign-in could not start:", 20
    tour = os.environ.get("VENTURE_HEADSET_CHECK_UI") == "1"
    if library_check:
        options, timeout = "--smoke-report log", 30
        if tour:
            options += " --smoke-view standalone-tour"
    if local:
        options, success, failed, timeout = (f"--smoke-import {local} --smoke-import-start",
                                             "Smoke import completed.", "Smoke import failed:", 600)
    if app:
        options, success, failed, timeout = (f"--smoke-install {app}", f"Smoke install of {app} completed.",
                                             f"Smoke install of {app} failed:", 1800)
    if prepare:
        if not re.fullmatch(r"[a-zA-Z0-9_]+(?:\.[a-zA-Z0-9_]+)+", prepare):
            sys.exit("Expected a package name")
        if shell(f"pm path {prepare}", check=False).strip():
            sys.exit("Game already installed")
        if not stage and "Default mode: default" not in shell(f"appops get {VENTURE} REQUEST_INSTALL_PACKAGES"):
            sys.exit("This preparation check requires the initial installation permission prompt")
        import uuid
        runtime = f"/data/local/tmp/venture-profile-{uuid.uuid4().hex}"
        profile = runtime_profile(stage)
        if stage and os.environ.get("VENTURE_HEADSET_NETWORK_PACKAGE") == prepare:
            profile["networkPackage"] = prepare
        if via_play:
            if os.environ.get("VENTURE_HEADSET_DISPLAY") != "new":
                sys.exit("Full Play needs its own temporary display")
            if (f"package:{prepare}" in shell(f"pm list packages -u {prepare}").splitlines() or
                    shell(f"if [ -e /sdcard/Android/obb/{prepare} ]; then echo present; fi").strip()):
                sys.exit("The test package or its expansion directory already exists")
            from tools.android.headset_sweep import unpaced_window
            duration = int(os.environ.get("VENTURE_HEADSET_RECORD_SECONDS", "0"))
            profile.update(installThroughPlay=True,
                           pluginState=os.environ.get("VENTURE_HEADSET_PLUGIN_STATE") == "1",
                           overlay=os.environ.get("VENTURE_HEADSET_PERFORMANCE_OVERLAY") == "1",
                           immediateFocus=os.environ.get("VENTURE_HEADSET_IMMEDIATE_FOCUS") == "1",
                           focusAfterFrame=os.environ.get("VENTURE_HEADSET_FOCUS_AFTER_FRAME") == "1",
                           startupFrames=os.environ.get("VENTURE_HEADSET_STARTUP_FRAMES") == "1",
                           sequentialImages=os.environ.get("VENTURE_HEADSET_SEQUENTIAL_IMAGES") == "1",
                           unpaced=unpaced_window(os.environ.get("VENTURE_HEADSET_UNPACED"), duration),
                           refresh=os.environ.get("VENTURE_HEADSET_REFRESH_HZ", ""),
                           viewSize=os.environ.get("VENTURE_HEADSET_VIEW_SIZE", ""))
            if route := os.environ.get("VENTURE_HEADSET_INPUT"):
                profile["playInput"] = json.loads(Path(route).read_text(encoding="utf-8-sig"))
                if not isinstance(profile["playInput"].get("events"), list):
                    sys.exit("Expected a test input timeline")
        if stage and os.environ.get("VENTURE_HEADSET_ISOLATED_APPLICATION") == "1":
            if profile.get("networkPackage") != prepare or not os.environ.get("VENTURE_HEADSET_STORE_ID"):
                sys.exit("Use a signed-in store game for the isolated test application")
            if shell(f"pm path {prepare}.venturetest", check=False).strip():
                sys.exit("Test package already installed")
            profile["isolatedApplication"] = True
            print("Isolated test application:", prepare + ".venturetest", flush=True)
        # An input timeline can be larger than the shell command-line limit.
        with tempfile.TemporaryDirectory() as temp:
            data = Path(temp) / "profile.json"
            data.write_text(json.dumps(profile), encoding="utf-8")
            adb("push", str(data), runtime)
            shell(f"chmod 644 {runtime}")
        store_id = os.environ.get("VENTURE_HEADSET_STORE_ID", "")
        if store_id and not re.fullmatch(r"[0-9]+(?:@[0-9]+)?", store_id):
            sys.exit("Expected a numeric store ID")
        options = f"--smoke-headset {runtime} --smoke-play --smoke-select {store_id or prepare}"
        success, failed, timeout = "Allow Venture to install apps", "Could not sign the game", 45
        if stage:
            timeout = 600  # Copy account downloads from app-private storage on the headset.
            success = f"Staged restricted game signed by Venture: {prepare}"
            failed = "A staged game already exists"
    try:
        shell(f"printf '%s\\n' {options} --smoke-seconds {timeout} > {ARGS} && chmod 644 {ARGS}")
        from contextlib import nullcontext
        from tools.android.headset_installer import install_permission
        # On Android the storage groups are assigned when the app process
        # starts. Granting this after startup can leave OBB writes unavailable.
        # In a first-install run Android grants installer access after
        # the launcher process has started. The inner scope in through_play
        # still checks the old mode and restores the grant on every exit.
        late = os.environ.get("VENTURE_HEADSET_LATE_INSTALL_PERMISSION") == "1"
        permission = install_permission(shell) if via_play and not late else nullcontext()
        with permission, test_display(shell), desk_session(shell):
            keep_display_awake(shell)
            shell(f"{start_command()} -n {VENTURE}/.VentureActivity")
            deadline = time.monotonic() + timeout + 10
            started = False
            last_pid = ""
            while time.monotonic() < deadline:
                time.sleep(1)
                keep_display_awake(shell)
                pid = shell(f"pidof -s {VENTURE}", check=False).strip()
                # A short launcher task may exit between samples. Inspect
                # its own final log once, including the signed staging result.
                exited = not pid.isdecimal() and bool(last_pid)
                if (library_check or stage) and exited:
                    pid = last_pid
                if not pid.isdecimal():
                    if started:
                        break
                    continue
                # Do not print sign-in URLs, account names or callbacks.
                log = adb("logcat", "-d", "--pid", pid, "-v", "brief")
                last_pid = pid
                if library_check:
                    result = re.search(r"Library check signedIn=(true|false) installed=(\d+) visible=(\d+) artworkTextures=(\d+)", log)
                    if result:
                        features = re.search(r"Launcher features controls=true display=true gameSettings=true "
                                             r"mods=true language=true mirror=false", log)
                        if not features:
                            print("Unexpected Android launcher feature visibility", flush=True)
                            return 1
                        if tour:
                            pages = re.search(r"UI tour landscapeTitle=\w+ settings=\w+ controls=\w+ "
                                              r"mods=\w+ gameControls=\w+ gameSettings=\w+", log)
                            print(pages[0] if pages else "UI tour missing", flush=True)
                            if not pages or pages[0].count("=true") != 6:
                                return 1
                        print(features[0], flush=True)
                        print(result[0], flush=True)
                        return int(result[1] != "true" or int(result[4]) == 0)
                    continue
                if not started:
                    print("Android launcher process started", flush=True)
                    started = True
                if success in log:
                    print(success if local or app or prepare else "Venture received a sign-in link. User authentication still required.", flush=True)
                    if via_play:
                        # Keep this process and its display until the launcher
                        # has installed the checked package and started it.
                        from tools.android.headset_sweep import sweep
                        os.environ.update(VENTURE_HEADSET_MODE="launch", VENTURE_HEADSET_SIGNED="1",
                                          VENTURE_HEADSET_PACKAGES=prepare)
                        with tempfile.TemporaryDirectory(dir=args.host_build_dir) as empty:
                            return sweep(args, apk, Path(empty), adb, shell, sign)
                    return 0
                if failed in log:
                    reason = next((hint for marker, hint in (
                        ("Sign in to Meta before installing", "sign-in required"),
                        ("Meta is limiting requests", "rate limited"),
                        ("Could not read the Meta library", "library refresh failed"),
                        ("No signed-in account owns", "no matching owner"),
                        ("cannot be downloaded", "delivery unavailable"),
                        ("unexpected end of stream", "incomplete network transfer"),
                        ("Connection timed out", "network timeout"),
                        ("File is incomplete", "incomplete file"),
                        ("Not enough free space", "insufficient storage"),
                        ("could not be verified", "verification failed"),
                    ) if marker in log), "see device")
                    sys.exit(f"{failed} {reason}")
                if exited and stage:
                    break
            sys.exit("No evidence of launcher operation completing")
    finally:
        shell(f"rm -f {ARGS}", check=False)
        if prepare:
            shell(f"rm -f {runtime}", check=False)


def hardware(abi: str, package: str, signed: Path) -> list[str]:
    """Only install a fresh fixture. Keep existing packages and logcat intact."""
    import uuid
    from tools.android.headset_sweep import boundary, desk_session
    if f"package:{package}" in shell(f"pm list packages -u {package}").splitlines():
        return [f"{package} already exists, refusing to replace it"]
    if shell(f"if [ -e /sdcard/Android/obb/{package} ]; then echo present; fi").strip():
        return [f"{package} already has expansion data"]
    marker = uuid.uuid4().hex
    adb("install", "-R", str(signed))
    try:
        with desk_session(shell):
            return observe_hardware(abi, package, marker, boundary)
    finally:
        adb("uninstall", package)


def stereo_errors(log: str) -> list[str]:
    """Compare the fixed-pose runtime's first twelve pairs with frames.cpp."""
    pixels = {}
    for match in re.finditer(r"Test eye pixel frame=(\d+) eye=(\d+) rgba=(\d+),(\d+),(\d+),(\d+)", log):
        frame, eye, *rgba = map(int, match.groups())
        pixels[frame, eye] = rgba
    for frame in range(1, 13):
        for eye in (0, 1):
            slot = (frame - 1) * (eye + 1) % 3
            expected = [(slot + 1) * 10, frame + 10, 204 if eye else 51, 255]
            actual = pixels.get((frame, eye))
            if actual != expected:
                return [f"frame {frame} eye {eye} expected {expected}, got {actual}"]
    return []


def observe_hardware(abi, package, marker, boundary):
    from tools.android.headset_sweep import keep_display_awake, start_command
    keep_display_awake(shell)
    shell(f"log -t VentureTestGame {marker}")
    profile = os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS")
    category = "" if profile in ("generic", "fixed") else "-c com.oculus.intent.category.VR"
    shell(f"{start_command()} -a android.intent.action.MAIN {category} -n {package}/.Play")
    end = time.monotonic() + 50
    log = ""
    while True:
        # The system log ring can wrap during startup. Keep lines from
        # this run once the unique marker has been seen.
        lines = adb("logcat", "-d", "-v", "brief", "VentureTestGame:I", "VentureQuestLayer:I", "*:S")
        if marker in lines:
            log = lines.partition(marker)[2]
        elif log:
            log += "\n".join(line for line in lines.splitlines() if line not in log)
        if re.search(r"frames (passed|failed)|done ", log) or time.monotonic() >= end:
            break
        if not log.strip() and boundary(shell):
            return [f"{abi}: headset boundary dialog blocked launch"]
        keep_display_awake(shell)
        time.sleep(1)
    print(log)
    if (profile == "fixed") != ("Venture fixed pose" in log):
        return [f"{abi}: wrong runtime or missing fixed pose evidence"]
    if profile == "fixed" and (errors := stereo_errors(log)):
        return [f"{abi}: {error}" for error in errors]
    runtime = shell(f"tail -80 /sdcard/Android/obb/{package}/venture/vrapi.log", check=False)
    print(runtime)
    if os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") and "Test build: minimal OpenXR" not in runtime:
        return [f"{abi}: missing restricted OpenXR runtime evidence"]
    installed = shell(f"dumpsys package {package}")
    if os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") and "android.permission.INTERNET" in installed:
        return [f"{abi}: fixture has network access"]
    if f"primaryCpuAbi={abi}" not in installed:
        return [f"{abi}: unexpected installed ABI"]
    return [f"{abi}: missing {s}" for s in ("start " + abi, "version Venture VrApi", "frames passed")
            if s not in log]


def direct(abi: str, apk: Path, venture_apk: Path, args) -> list[str]:
    """--direct: the game adapted on the PC by venture_adapt_game (the code Play
    runs on the headset) for this device, installed with adb and started."""
    package = f"org.venture_emu.testgame.{SUFFIX[abi]}"
    tool = args.host_build_dir / "bin" / ("venture_adapt_game.exe" if os.name == "nt" else "venture_adapt_game")
    if not tool.exists():
        sys.exit(f"headset_play_test: {tool} is missing: build venture_adapt_game in the PC tree")
    work = args.build_dir / "test_game" / "direct"
    work.mkdir(parents=True, exist_ok=True)
    unsigned, signed = work / f"{abi}-unsigned.apk", work / f"{abi}.apk"
    abis = shell("getprop ro.product.cpu.abilist").strip()
    api = shell("getprop ro.build.version.sdk").strip()
    print(f"headset_play_test: {abi}: adapting on the PC for ABIs {abis}, API {api}")
    adapted = subprocess.run([str(tool), str(apk), str(venture_apk), str(unsigned), "--abis", abis, "--api", api,
                              *(["--restricted", os.environ["VENTURE_REQUIRE_XR_FALLBACKS"]]
                                if args.hardware and os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") else []),
                              "--xr-minor", "0", "--ext", "XR_KHR_opengl_es_enable:10",
                              "--ext", "XR_KHR_android_create_instance:3"], capture_output=True, text=True)
    if adapted.returncode:
        return [f"{abi}: adapting failed: {adapted.stderr.strip()}"]
    if f"abi={abi}" not in adapted.stdout:
        return [f"{abi}: the plan picked {adapted.stdout.strip()}"]
    sign(unsigned, signed, args.build_dir)
    if args.hardware:
        return hardware(abi, package, signed)
    shell(f"pm uninstall {package}", check=False)
    adb("install", str(signed))
    logcat = launch_log()
    print(f"headset_play_test: {abi}: starting the game")
    shell(f"monkey -p {package} -c android.intent.category.LAUNCHER 1")
    wait_for("the game", lambda: re.search(rf"done {abi}|Fatal signal|FATAL EXCEPTION", logcat()), 120)
    return game_checks(abi, package, logcat())


def verify_game_signature(build_dir: Path, package: str) -> None:
    """Check the APK Android actually installed using the SDK's verifier."""
    from tools.android.build_apk import exe
    tools = json.loads((build_dir / "test_game" / "tools.json").read_text())
    java = exe(Path(tools["java_home"]) / "bin", "java")
    verifier = Path(tools["build_tools"]) / "lib" / "apksigner.jar"
    paths = shell(f"pm path {package}").splitlines()
    base = next((path.removeprefix("package:") for path in paths
                 if path.startswith("package:/") and path.endswith("/base.apk")), None)
    if not base:
        sys.exit(f"headset_play_test: cannot locate the installed base APK for {package}")
    with tempfile.TemporaryDirectory() as folder:
        installed = Path(folder) / "base.apk"
        adb("pull", base, str(installed))
        subprocess.run([str(java), "-jar", str(verifier), "verify", str(installed)], check=True)


def cold_platform_check(abi: str, package: str, installed: str) -> list[str]:
    """Open the fixture again with both processes stopped. Only Venture can launch a player."""
    print(f"headset_play_test: {abi}: cold Platform service")
    shell(f"am force-stop {installed}")
    shell(f"am force-stop {VENTURE}")
    if installed == package:
        logcat = launch_log()
        shell(f"am start -n {package}/.Play")
    else:
        logcat = run_venture(["--smoke-headset", f"{FILES}/runtime.json", "--smoke-play",
                              "--smoke-select", package, "--smoke-seconds", "600"])
    wait_for("the cold game start", lambda: re.search(rf"done {abi}|Fatal signal|FATAL EXCEPTION", logcat()), 120)
    log = logcat()
    if f"done {abi}" not in log or f"serving {package} (app " not in log:
        return [f"{abi}: cold Platform service did not identify the game"]
    if "expansions: main=1 patch=1" not in log:
        return [f"{abi}: the second Play lost an expansion"]
    if "expansion assets: overflow1=1 overflow2=1" not in log:
        return [f"{abi}: the second Play lost an overflow file"]
    if installed != package and "verified private APK ready, player reused" not in log:
        return [f"{abi}: the second Play did not reuse the signed game"]
    # The emulator test imports its own local game without signing in.
    if f"{package} platform identity error -20001" not in log:
        return [f"{abi}: the cold broker did not report the signed-out account"]
    return []


def check_install_conflict(package: str, apk: Path) -> None:
    """On the emulator only, the original test APK uses a different key from Play."""
    adb("install", "-R", str(apk))
    logcat = run_venture(["--smoke-headset", f"{FILES}/runtime.json", "--smoke-play", "--smoke-select", package,
                          "--smoke-seconds", "600"])
    wait_for("Play to report the existing signing key conflict",
             lambda: "Venture cannot verify the installed copy" in logcat(), 120)
    base = next((p[8:] for p in shell(f"pm path {package}").splitlines()
                 if p.startswith("package:/data/app/") and p.endswith("/base.apk")), None)
    if not base or shell(f"sha256sum {shlex.quote(base)}").split()[:1] != [hashlib.sha256(apk.read_bytes()).hexdigest()]:
        sys.exit("headset_play_test: installed fixture changed during the conflict check")
    print("headset_play_test: existing game kept its original APK")
    shell(f"pm uninstall {package}")


def play(abi: str, apk: Path, a32: bool, build_dir: Path) -> list[str]:
    package = f"org.venture_emu.testgame.{SUFFIX[abi]}"
    problems: list[str] = []
    installed = package
    if (os.environ.get("VENTURE_HEADSET_PICO") == "1" and abi == "arm64-v8a"
            and int(shell("getprop ro.build.version.sdk")) >= 30):
        # A hosted game must get through application startup and then
        # hand off from its Java splash screen to the private NativeActivity.
        package = "org.venture_emu.testgame.splash"
        apk = apk.with_name("testgame-hosted.apk")
        if not apk.is_file():
            sys.exit(f"headset_play_test: {apk} is missing: build venture_test_game_apks")
        installed = "org.venture_emu.play.g" + hashlib.sha256(package.encode()).hexdigest()[:32]
        shell(f"pm uninstall {installed}", check=False)
    remote = f"{FILES}/{apk.name}"
    shell(f"pm uninstall {package}", check=False)
    shell(f"rm -rf /sdcard/Android/obb/{package}", check=False)
    adb("push", str(apk), remote)
    shell(f"chmod 644 {remote}")
    # Use only our emulator fixture's source files. The game itself computes
    # the destination from the OBB folder Android gives its NativeActivity.
    for kind in ("main", "patch", "overflow1", "overflow2"):
        expansion = f"{FILES}/{kind}.1.{package}.obb"
        shell(f"printf %s {kind} > {expansion} && chmod 644 {expansion}")

    print(f"headset_play_test: {abi}: importing")
    logcat = run_venture(["--smoke-import", remote, "--smoke-import-start"])
    imported = wait_for("the import", lambda: re.search(r"Smoke import (completed|failed.*)", logcat()), 180)
    if imported.group(1) != "completed":
        return [f"{abi}: {imported.group(0)}"]

    if abi == "arm64-v8a":
        check_install_conflict(package, apk)

    print(f"headset_play_test: {abi}: playing")
    logcat = run_venture(["--smoke-headset", f"{FILES}/runtime.json", "--smoke-play", "--smoke-select", package,
                          "--smoke-seconds", "600"])
    expect_run = abi != "armeabi-v7a" or a32
    end = time.monotonic() + 300
    tapped = False
    while time.monotonic() < end:
        log = logcat()
        if f"done {abi}" in log:
            break
        if NO_A32 in log:
            break
        if re.search(r"Venture's installer failed|The install failed", log):
            break
        if not tapped and tap_install():
            tapped = True
            print(f"headset_play_test: {abi}: confirmed the install")
        time.sleep(2)
    log = logcat()
    if not expect_run:
        if NO_A32 not in log:
            problems.append(f"{abi}: the device has no 32-bit ABI, and Play did not say so")
        if shell(f"pm path {package}", check=False).strip():
            problems.append(f"{abi}: installed although the device cannot run it")
        return problems

    problems += game_checks(abi, installed, log)
    if "expansions: main=1 patch=1" not in log:
        problems.append(f"{abi}: the game could not read its main and patch expansions")
    if "expansion assets: overflow1=1 overflow2=1" not in log:
        problems.append(f"{abi}: the game could not read its overflow files from the asset catalog")
    if installed != package:
        if "startup resources and metadata loaded" not in log:
            problems.append(f"{abi}: the splash screen did not resolve startup resources and metadata")
        if "verified private APK ready, player installed" not in log:
            problems.append(f"{abi}: the first Play did not verify and stage the publisher APK")
        if shell(f"pm path {package}", check=False).strip():
            problems.append(f"{abi}: Play installed the game under its original ID")
    # The fixture calls the Platform SDK synchronously in NativeActivity.onCreate.
    # Even a signed-out import must reach the app's broker and pass its caller
    # and signer checks. A failed identity lookup still returns from the SDK.
    if f"serving {package} (app " not in log:
        problems.append(f"{abi}: the Platform broker did not identify the game during startup")
    if "openxr: layer before=1 init=0 after=1" not in log:
        problems.append(f"{abi}: the game's OpenXR loader did not discover the Quest layer at startup")
    if any("not installed" in problem for problem in problems):
        return problems
    verify_game_signature(build_dir, installed)
    problems += cold_platform_check(abi, package, installed)

    # The debug report's headset check, with the game's Venture logs.
    print(f"headset_play_test: {abi}: debug report")
    logcat = run_venture(["--smoke-headset", f"{FILES}/runtime.json", "--smoke-select", package,
                          "--smoke-debug-report", "log"])
    done = wait_for("the debug report", lambda: re.search(r"Smoke debug report (written|failed.*)", logcat()), 300)
    if done.group(1) != "written":
        return problems + [f"{abi}: {done.group(0)}"]
    marker = "[report] | "
    report = "\n".join(line.split(marker, 1)[1] for line in logcat().splitlines() if marker in line)
    expected = ["=== Headset ===", "OpenXR: Emulated OpenXR runtime", f"({package})",
                f"Runs: natively, {abi}", "Replaced: libvrapi.so with Venture's VrApi",
                "Replaced: libopenxr_loader.so with the Khronos loader",
                "signed by Venture: yes, adapted by this Venture: yes", "=== platform.log", "=== vrapi.log",
                "Game records since last setup:", "Platform log, VrApi log", "OpenXR loader initialized",
                "Venture's Platform loader is attached", f"vrapi for {abi}"]
    if installed != package:
        expected.extend(["Hosted APK: verified during setup", "resources mounted", "activity created"])
    if os.environ.get("VENTURE_HEADSET_PICO") == "1":
        expected.extend(["com.picovr.intent.category.VR", "Meta-data set: pvr.app.type=vr"])
    for needed in expected:
        if needed not in report:
            problems.append(f"{abi}: the debug report lacks '{needed}'")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build-dir", type=Path, default=Path("build/windows-android-arm64" if os.name == "nt"
                                                               else "build/linux-android-arm64"))
    parser.add_argument("--hardware", action="store_true", help="run stereo frames on VENTURE_HEADSET_SERIAL")
    parser.add_argument("--abi", action="append", choices=sorted(SUFFIX), help="default: both")
    parser.add_argument("--direct", action="store_true",
                        help="adapt each game on the PC and install it with adb, without the Venture app")
    parser.add_argument("--host-build-dir", type=Path, default=Path("build/windows-agent"),
                        help="the PC tree with venture_adapt_game (--direct)")
    args = parser.parse_args()
    if args.hardware:
        serial = os.environ.get("VENTURE_HEADSET_SERIAL")
        if not serial:
            print("Set VENTURE_HEADSET_SERIAL to opt into the physical headset test")
            return 77
        os.environ["ANDROID_SERIAL"] = serial
        os.environ.pop("VENTURE_APK_KEYSTORE", None)
        if tree := os.environ.get("VENTURE_HEADSET_ANDROID_BUILD"):
            args.build_dir = Path(tree)
        args.direct = True

    apks = sorted((args.build_dir / "apk").glob("venture-*-android-arm64.apk"))
    if not apks:
        sys.exit(f"headset_play_test: no Venture APK in {args.build_dir / 'apk'}")
    games = {abi: args.build_dir / "test_game" / f"testgame-{abi}.apk" for abi in SUFFIX}
    for abi, apk in games.items():
        if not apk.exists():
            sys.exit(f"headset_play_test: {apk} is missing: build venture_test_game_apks")
    if adb("get-state", check=False).strip() != "device":
        sys.exit("headset_play_test: no authorized device")
    if args.hardware and os.environ.get("VENTURE_HEADSET_LAUNCHER") in ("1", "installed"):
        return launcher_check(apks[-1], args)
    if not args.hardware and "1" not in (shell("getprop ro.boot.qemu", check=False) +
                                         shell("getprop ro.kernel.qemu", check=False)):
        sys.exit("headset_play_test: the device is not an emulator; use --hardware")

    abilist32 = shell("getprop ro.product.cpu.abilist32").strip().split(",")
    a32 = "armeabi-v7a" in abilist32
    print(f"headset_play_test: device ABIs {shell('getprop ro.product.cpu.abilist').strip()}, "
          f"32-bit {','.join(abilist32) or 'none'}")

    problems: list[str] = []
    if args.direct:
        defaults = list(SUFFIX)
        if args.hardware:
            abis = shell("getprop ro.product.cpu.abilist").strip().split(",")
            defaults = [abi for abi in SUFFIX if abi in abis]
            if not defaults:
                sys.exit("No supported ARM ABI")
        from contextlib import nullcontext
        from tools.android.headset_sweep import sweep, test_display, verify_runtime
        if args.hardware:
            verify_runtime(apks[-1])
        with test_display(shell) if args.hardware else nullcontext():
            if args.hardware and os.environ.get("VENTURE_HEADSET_LIBRARY"):
                return sweep(args, apks[-1], Path(os.environ["VENTURE_HEADSET_LIBRARY"]), adb, shell, sign)
            for abi in args.abi or defaults:
                problems += direct(abi, games[abi], apks[-1], args)
        for problem in problems:
            print(f"headset_play_test: FAIL {problem}")
        if not problems:
            print("headset_play_test: passed")
        return 1 if problems else 0

    adb("install", "-r", str(apks[-1]))
    # A fresh Venture: its data is cleared, so this runs only on an emulator.
    shell(f"pm clear {VENTURE}")
    shell(f"appops set {VENTURE} REQUEST_INSTALL_PACKAGES allow")
    shell(f"rm -rf {FILES} && mkdir -p {FILES} && chmod 755 {FILES}")
    profile = runtime_profile(os.environ.get("VENTURE_HEADSET_PICO") == "1")
    shell(f"echo {shlex.quote(json.dumps(profile))} > {FILES}/runtime.json && chmod 644 {FILES}/runtime.json")
    try:
        for abi in args.abi or ["arm64-v8a", "armeabi-v7a"]:
            problems += play(abi, games[abi], a32, args.build_dir)
    finally:
        shell(f"rm -rf {ARGS} {FILES}", check=False)
        shell(f"am force-stop {VENTURE}", check=False)
    for problem in problems:
        print(f"headset_play_test: FAIL {problem}")
    if not problems:
        print("headset_play_test: passed")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
