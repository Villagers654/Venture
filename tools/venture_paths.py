"""Shared, read-only data-root resolution for every Python tool.

The native shared paths module performs migration at application startup. Tools
never migrate the owner's data; they keep using the existing root/cache until then.
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Mapping

LEGACY_DATA_ENV = "QUESTPORT_DATA_DIR"  # rebrand: legacy branch interoperability
LEGACY_WINDOWS_DIR = "QuestPort"  # rebrand: legacy data directory
LEGACY_POSIX_DIR = "questport"  # rebrand: legacy data directory
LEGACY_POLICY_ENV = {
    "VENTURE_GPU_DEADLINE": "QUESTPORT_GPU_DEADLINE",  # rebrand: legacy main policy
    "VENTURE_GPU_POLICY_ADMITTED": "QUESTPORT_GPU_POLICY_ADMITTED",  # rebrand: legacy main policy
    "VENTURE_STOP_EVENT": "QP_STOP_EVENT",  # rebrand: legacy main policy
    "VENTURE_ANGLE_DIR": "QP_ANGLE_DIR",  # rebrand: legacy main policy
}


# Default runtime of the platform's release build, relative to the checkout.
RUNTIME = ("build/windows-release/bin/venture-runtime.exe" if os.name == "nt"
           else "build/linux-release/bin/venture-runtime")


# Recorded routes press the Quest controller's left menu button for the game's menu
# ("menu": true). Venture's default menu on Touch is that button and both stick clicks
# pressed together; a replay keeps the button alone, as recorded, so a route's
# simultaneous stick clicks never open the menu.
ROUTE_CONTROLS = json.dumps({
    profile: {"menu": {"mode": "button", "first": "/user/hand/left/input/menu/click", "holdMs": 500}}
    for profile in ("/interaction_profiles/oculus/touch_controller",
                    "/interaction_profiles/meta/touch_controller_plus",
                    "/interaction_profiles/facebook/touch_controller_pro")})


def route_controls(env: dict[str, str]) -> dict[str, str]:
    """Give a replay of a recorded route its menu button unless controls are set explicitly."""
    env.setdefault("VENTURE_CONTROLS", ROUTE_CONTROLS)
    return env


POLICY_ENV = ("VENTURE_GPU_POLICY_ADMITTED", "VENTURE_GPU_DEADLINE", "VENTURE_STOP_EVENT", "VENTURE_GPU_PRIORITY",
              "VENTURE_GPU_QUIET_METRICS", "VENTURE_GPU_QUIET_OWNER",
              "VENTURE_GPU_QUIET_CONTROL", "VENTURE_GPU_QUIET_REQUEST",
              "VENTURE_QUIET_WINDOW_ID", "VENTURE_QUIET_WINDOW_REPORT",
              "VENTURE_GPU_MEASUREMENT_CONTROL")


def policy_path(root: Path) -> Path:
    """Prefer the shared checkout's policy; bare repositories have no such checkout."""
    root = root.resolve()
    try:
        common = subprocess.run(
            ["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
            cwd=root, capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        common = ""
    if common:
        shared = Path(common).parent / "tools/gpu_policy.py"
        if shared.is_file():
            return shared.resolve()
    local = root / "tools/gpu_policy.py"
    if not local.is_file():
        raise FileNotFoundError(f"No admission policy in checkout {root}")
    return local


def session_bus_environment(env: Mapping[str, str], runtime_dir: Path | None = None) -> dict[str, str]:
    """Give a POSIX run the user's D-Bus session bus, as a desktop launch has.

    SSH, cron and distrobox shells often lack DBUS_SESSION_BUS_ADDRESS and
    XDG_RUNTIME_DIR. The runtime then cannot reach the Secret Service, finds no
    Meta session (stage=vault-session) and games fail their entitlement check.
    """
    result = dict(env)
    if os.name == "nt" or result.get("DBUS_SESSION_BUS_ADDRESS"):
        return result
    run = Path(result.get("XDG_RUNTIME_DIR") or runtime_dir or f"/run/user/{os.getuid()}")
    if (run / "bus").is_socket():
        result.setdefault("XDG_RUNTIME_DIR", str(run))
        result["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path={run / 'bus'}"
    return result


def isolated_environment(env: Mapping[str, str], prefixes: tuple[str, ...]) -> dict[str, str]:
    """Drop workload tuning flags but keep the outer policy's admission, deadline, stop event and lane.

    The rebrand moved those policy names under the VENTURE_ prefix that run tools strip.
    """
    return session_bus_environment(
        {k: v for k, v in env.items() if k in POLICY_ENV or not k.startswith(prefixes)})


def policy_value(env: Mapping[str, str], key: str, default=None):
    """Bridge the current main policy while worktrees transition independently."""
    return env.get(key, env.get(LEGACY_POLICY_ENV.get(key, ""), default))


def compatibility_environment(env: Mapping[str, str]) -> dict[str, str]:
    """Keep main's admission/shutdown protocol usable by unmerged binaries."""
    result = dict(env)
    for current, legacy in {**LEGACY_POLICY_ENV, "VENTURE_DATA_DIR": LEGACY_DATA_ENV}.items():
        value = env.get(current) or env.get(legacy)
        if value:
            result[current] = result[legacy] = value
    return result


def compatible_status(status: dict) -> dict:
    """Read old main's CLI and saved measurement status without changing it.

    Temporary for live CLI cross-use; retained for historical measurement reads.
    """
    result = dict(status)
    for old, current in ((f"{LEGACY_POSIX_DIR}_runs", "venture_runs"),
                         (f"other_{LEGACY_POSIX_DIR}_runs", "other_venture_runs"),
                         (f"{LEGACY_POSIX_DIR}_runtime_workers", "venture_runtime_workers")):
        for prefix in ("", "segment_"):
            for suffix in ("", "_start", "_end"):
                old_key, new_key = prefix + old + suffix, prefix + current + suffix
                if new_key not in result and old_key in result:
                    result[new_key] = result[old_key]
    return result


def game_cache_dir(install: Path, data: Path, env: Mapping[str, str] | None = None) -> Path:
    """Where the runtime will prepare an installed game, without creating or moving anything."""
    env = os.environ if env is None else env
    folder = None
    if env.get("VENTURE_ISOLATED_GAME_CACHE") == "1":
        folder = data
    else:
        try:
            settings = json.loads((data / "settings.json").read_text(encoding="utf-8"))
            value = settings.get("cacheDirectory") if isinstance(settings, dict) else None
            if isinstance(value, str) and "\0" not in value and Path(value).is_absolute():
                folder = Path(os.path.normpath(value))
        except (OSError, ValueError):
            pass
    if folder is None:
        return install / ".venture-cache"
    # --game also accepts a standalone install outside the library layout.
    package, version = install.parent.name, install.name
    try:
        plan = json.loads((install / "plan.json").read_text(encoding="utf-8"))
        if isinstance(plan, dict):
            name = plan.get("package")
            if isinstance(name, str) and re.fullmatch(r"[a-zA-Z0-9_]+(?:\.[a-zA-Z0-9_]+)+", name):
                package = name
            code = str(plan.get("versionCode"))
            if not plan.get("pinned") and re.fullmatch(r"[0-9]+", code):
                version = code
    except (OSError, ValueError):
        pass
    return folder / ".venture-cache" / package / version


def data_dir(env: Mapping[str, str] | None = None, *, windows: bool | None = None,
             home: Path | None = None) -> Path:
    env = os.environ if env is None else env
    for key in ("VENTURE_DATA_DIR", LEGACY_DATA_ENV):
        if env.get(key):
            return Path(env[key])
    windows = os.name == "nt" if windows is None else windows
    home = Path.home() if home is None else home
    if windows:
        base = Path(env.get("LOCALAPPDATA") or home / "AppData/Local")
        current, legacy = base / "Venture", base / LEGACY_WINDOWS_DIR
    else:
        xdg = Path(env.get("XDG_DATA_HOME", ""))
        base = xdg if xdg.is_absolute() else Path(env.get("HOME") or home) / ".local/share"
        current, legacy = base / "venture", base / LEGACY_POSIX_DIR
    # Tool provisioning follows the transition precedence even before either
    # default exists; native startup alone owns the atomic migration.
    return current if current.exists() else legacy


if __name__ == "__main__":
    # CMake consumes this CLI's bytes as UTF-8, including non-ANSI overrides.
    sys.stdout.reconfigure(encoding="utf-8")
    print(data_dir())
