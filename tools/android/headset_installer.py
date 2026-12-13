# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise Venture's own Android installer on a temporary test display."""
from __future__ import annotations

from contextlib import contextmanager
import hashlib
import os
import re
import time
from xml.etree import ElementTree as ET

VENTURE = "org.venture_emu.venture"
INSTALLER = "com.android.packageinstaller"


def install_mode(shell):
    result = shell(f"cmd appops get {VENTURE} REQUEST_INSTALL_PACKAGES")
    match = re.search(r"(?m)^(?:REQUEST_INSTALL_PACKAGES|Default mode): (\w+)", result)
    return match[1] if match else None


@contextmanager
def install_permission(shell):
    """Scope this opt-in to Venture. Preserve grants and explicit denials."""
    mode = install_mode(shell)
    if mode == "allow":
        yield
        return
    if mode != "default" or os.environ.get("VENTURE_HEADSET_TEMPORARY_INSTALL_PERMISSION") != "1":
        raise SystemExit("Venture needs permission to request Android installs")
    try:
        shell(f"cmd appops set {VENTURE} REQUEST_INSTALL_PACKAGES allow")
        if install_mode(shell) != "allow":
            raise SystemExit("Could not enable the test installation permission")
        yield
    finally:
        shell(f"cmd appops set {VENTURE} REQUEST_INSTALL_PACKAGES default")
        if install_mode(shell) != "default":
            raise SystemExit("Could not restore Venture's installation permission")
        print("Restored Venture install permission", flush=True)


def active_session(dump, package):
    """Require one live Android install, committed by Venture for this game."""
    if not dump.startswith("Active install sessions:"):
        return False
    active = re.split(r"(?m)^(?:Finalized|Historical) install sessions:", dump)[0]
    parts = re.split(r"(?m)^\s*(?:Active )?Session \d+:", active)
    if len(parts) != 2:
        return False
    # PackageInstaller wraps long lines, even inside package names.
    fields = set(re.sub(r"\r?\n  ", "", parts[1]).split())
    return {f"mOriginalInstallerPackageName={VENTURE}", f"appPackageName={package}",
            "mCommitted=true", "mDestroyed=false"} <= fields


def install_button(xml):
    try:
        root = ET.fromstring(xml)
    except ET.ParseError:
        return None
    matches = []
    for node in root.iter("node"):
        if (node.get("package") != INSTALLER
                or node.get("resource-id") not in ("android:id/button1", INSTALLER + ":id/button1")
                or node.get("text", "").strip().upper() != "INSTALL" or node.get("enabled") != "true"
                or node.get("clickable") != "true"):
            continue
        bounds = re.fullmatch(r"\[(\d+),(\d+)\]\[(\d+),(\d+)\]", node.get("bounds", ""))
        if bounds:
            x1, y1, x2, y2 = map(int, bounds.groups())
            if x1 < x2 and y1 < y2:
                matches.append(((x1 + x2) // 2, (y1 + y2) // 2))
    return matches[0] if len(matches) == 1 else None


def confirm(shell, display, package, folder):
    from tools.android.headset_sweep import owns_window

    def focused():
        return owns_window(shell("dumpsys window displays"), display, INSTALLER, "mCurrentFocus")

    def expected():
        sessions = shell("dumpsys package installs | sed -n '1,/^[FH].*install sessions:/p'")
        return active_session(sessions, package)

    if not focused() or not expected():
        return False
    path = folder + "/confirm.xml"
    try:
        xml = shell(f"uiautomator dump {path} >/dev/null && cat {path}", check=False)
        point = install_button(xml)
        if not point or not expected() or not focused():
            return False
        shell(f"input -d {display} tap {point[0]} {point[1]}")
        print("Confirmed the screened game's Android Install prompt", flush=True)
        return True
    finally:
        shell(f"rm -f {path}", check=False)


def installed_by_play(shell, package, digest):
    owner = shell(f"pm list packages -i {package}").splitlines()
    if not any(line.split() == [f"package:{package}", f"installer={VENTURE}"] for line in owner):
        return False
    paths = shell(f"pm path {package}").splitlines()
    if len(paths) != 1 or not re.fullmatch(r"package:/data/app/[\w./=+~-]+/base\.apk", paths[0]):
        return False
    actual = shell("sha256sum " + paths[0].removeprefix("package:")).split()
    return bool(actual and actual[0] == digest)


def matches_store_package(package, original, online, isolated):
    # The catalog entry is always the original application. The test-only
    # per-package Vulkan isolation has exactly one permissible suffix.
    return bool(original and original == online and
                re.fullmatch(r"[a-zA-Z0-9_]+(?:\.[a-zA-Z0-9_]+)+", original)
                and package == original + (".venturetest" if isolated else ""))


def own_game_process(processes, pid, package):
    """Match the exact command and its Android runtime parent before stopping our test."""
    commands = {}
    for line in processes.splitlines():
        parts = line.split(None, 2)
        if len(parts) == 3 and parts[0].isdecimal() and parts[1].isdecimal():
            commands[parts[0]] = parts[1], parts[2].strip()
    parent, command = commands.get(pid, ("", ""))
    return command == package and commands.get(parent, ("", ""))[1] in ("zygote", "zygote64")


def repeat_launch(shell, package, dest, sha):
    """Keep game-created state across a second diagnostic launch. Rotate only our recorder output."""
    component = shell("cmd package resolve-activity --brief -a android.intent.action.MAIN "
                      f"-c android.intent.category.LAUNCHER {package}").strip().splitlines()
    activity = component[-1].removeprefix(package + "/") if component else ""
    if (not activity or component[-1] != f"{package}/{activity}"
            or not re.fullmatch(r"[A-Za-z0-9_.]+", activity)):
        raise SystemExit("No unambiguous launcher activity for the test game")
    pid = shell(f"pidof -s {package}", check=False).strip()
    if not installed_by_play(shell, package, sha):
        raise SystemExit("The installation no longer matches the verified game")
    if pid:
        if not own_game_process(shell("ps -A -o PID,PPID,ARGS"), pid, package):
            raise SystemExit("The running title no longer matches the verified game")
        shell(f"am force-stop {package}")
    if shell(f"pidof -s {package}", check=False).strip():
        raise SystemExit("Could not stop the test game")
    shell(f"cd {dest}/venture-test && mkdir ../venture-first-recording && "
          'for f in frame-*.png frames.jsonl layers.jsonl submitted-*.jsonl workload.json '
          '../venture/vrapi.log ../venture/questlayer.log ../venture/platform.log; do '
          'if [ -f "$f" ]; then mv "$f" ../venture-first-recording/ || exit 1; fi; done')
    return activity


def through_play(package, signed, abi, folder, adb, shell):
    from tools.android.headset_sweep import record_game, unpaced_window

    display = os.environ.get("VENTURE_HEADSET_DISPLAY", "")
    duration = int(os.environ.get("VENTURE_HEADSET_RECORD_SECONDS", "0"))
    if (not display.isdecimal() or int(display) <= 0 or not 1 <= duration <= 1800
            or not matches_store_package(package, os.environ.get("VENTURE_HEADSET_PREPARE"),
                                         os.environ.get("VENTURE_HEADSET_NETWORK_PACKAGE"),
                                         os.environ.get("VENTURE_HEADSET_ISOLATED_APPLICATION") == "1")):
        raise SystemExit("Full Play requires a screened store game, recording and a test display")
    dest = f"/sdcard/Android/obb/{package}"
    if (f"package:{package}" in shell(f"pm list packages -u {package}").splitlines()
            or shell(f"if [ -e {dest} ]; then echo present; fi").strip()):
        raise SystemExit("Game already present")
    digest = hashlib.sha256()
    with signed.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    sha = digest.hexdigest()
    with install_permission(shell):
        try:
            launched_at = shell("date +%s.%N").strip()
            shell(f"mkdir {folder}/screened-{sha}")
            launcher_pid = shell(f"pidof -s {VENTURE}").strip()
            print("Waiting for Venture's PackageInstaller session", flush=True)
            confirmed = False
            end = time.monotonic() + 90
            while time.monotonic() < end:
                time.sleep(1)
                game_pid = shell(f"pidof -s {package}", check=False).strip()
                if game_pid.isdecimal():
                    break
                if launcher_pid.isdecimal():
                    result = adb("logcat", "-d", "--pid", launcher_pid, "-v", "brief", "Venture:W", "*:S")
                    for error in ("No matching screen result", "Game already installed",
                                  "Allow Venture to install apps", "The install was cancelled", "The install failed",
                                  "Could not start the install", "This headset cannot install", "Could not start the game",
                                  "Venture cannot write the game", "Could not copy", "Could not create",
                                  "The game is installed but has nothing to start"):
                        if error in result:
                            return "Venture Play failed", error
                if not confirmed:
                    confirmed = confirm(shell, display, package, folder)
            else:
                return "Venture did not start the game", ""
            if not installed_by_play(shell, package, sha):
                return "installer or digest mismatch", ""
            info = shell(f"dumpsys package {package}")
            if f"primaryCpuAbi={abi}" not in info or "android.permission.INTERNET" not in info:
                return "installed ABI or network mismatch", ""
            if shell(f"test -f {dest}/plan.json && test -f {dest}/venture-test/record && echo ready",
                     check=False).strip() != "ready":
                return "missing catalog or recording markers", ""
            print("Verified Venture installer, signed APK digest and game launch", flush=True)
            window = unpaced_window(os.environ.get("VENTURE_HEADSET_UNPACED"), duration)
            result = record_game(package, "", dest, adb, shell, True, duration, window,
                                 launched_at=launched_at, launched_pid=game_pid)
            if (os.environ.get("VENTURE_HEADSET_RELAUNCH") == "1"
                    and os.environ.get("VENTURE_REQUIRE_XR_FALLBACKS") == "fixed"
                    and result[0] in ("repeated Unity null reference", "exited")):
                print("First launch:", result[0], flush=True)
                activity = repeat_launch(shell, package, dest, sha)
                second = record_game(package, activity, dest, adb, shell, True, duration, window)
                print("Subsequent launch:", second[0], flush=True)
                # Never turn a failed first-run test green by retrying.
            return result
        finally:
            shell(f"rmdir {folder}/screened-{sha}", check=False)
            if installed_by_play(shell, package, sha):
                adb("uninstall", package)
