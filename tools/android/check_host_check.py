#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the two offline Android diagnostic APKs without an attached headset."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import subprocess
import zipfile


HOST = "org.venture_emu.hostcheck"
ORBIT = "org.venture_emu.orbit"
ACTIVITY = ORBIT + ".OrbitActivity"
NATIVE = "lib/arm64-v8a/libventure_orbit.so"
PERMISSIONS = {"org.khronos.openxr.permission.OPENXR", "org.khronos.openxr.permission.OPENXR_SYSTEM"}


def require(ok: bool, message: str) -> None:
    if not ok:
        raise SystemExit("Host Check verification failed: " + message)


def run(*args) -> str:
    return subprocess.check_output(args, text=True, encoding="utf-8")


def inspect(apk: Path, package: str, tools: Path, jdk: Path) -> str:
    suffix = ".exe" if os.name == "nt" else ""
    aapt = tools / ("aapt2" + suffix)
    badging = run(aapt, "dump", "badging", apk)
    require(f"package: name='{package}'" in badging, f"wrong application ID for {apk.name}")
    require(set(re.findall(r"^uses-permission[^:]*: name='([^']+)'", badging, re.M)) == PERMISSIONS,
            "unexpected permissions")
    require("native-code: 'arm64-v8a'" in badging, "missing ARM64 code")
    xml = run(aapt, "dump", "xmltree", "--file", "AndroidManifest.xml", apk)
    activities = xml.split("E: activity (")[1:]
    require(len(activities) == (2 if package == HOST else 1), "unexpected activity count")
    guest = next((a for a in activities if f'="{ACTIVITY}"' in a), "")
    require(bool(guest), "missing Orbit Check activity")
    require('="org.khronos.openxr.intent.category.IMMERSIVE_HMD"' in guest, "missing immersive category")
    if package == HOST:
        require('=".OrbitFactory"' in xml and '=":game"' in guest, "missing factory or :game process")
        require(f'="{HOST}.game"' in guest, "missing dedicated VR task")
        require(bool(re.search(r":exported\([^)]+\)=false", guest)), "the hosted activity must be private")
        require("android.intent.category.LAUNCHER" not in guest and
                f"launchable-activity: name='{HOST}.HostCheckActivity'" in badging, "wrong launcher activity")
    else:
        require(f"launchable-activity: name='{ACTIVITY}'" in badging, "control cannot launch independently")
    run(tools / ("zipalign" + suffix), "-c", "-P", "16", "4", apk)
    # At the manifest minimum (29) apksigner only needs to verify v3. Ask it
    # to verify the v2 block as well, without changing the packaged min SDK.
    certs = run(jdk / "bin" / ("java" + suffix), "-jar", tools / "lib" / "apksigner.jar",
                "verify", "--min-sdk-version", "24", "--verbose", "--print-certs", apk)
    for version in ("v2", "v3"):
        require(bool(re.search(rf"Verified using {version} scheme .*: true", certs)), f"missing {version} signature")
    hashes = re.findall(r"certificate SHA-256 digest: ([0-9a-fA-F]{64})", certs)
    require(len(hashes) == 1, "expected one verified signer")
    return hashes[0]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", type=Path)
    parser.add_argument("control", type=Path)
    parser.add_argument("--build-tools", type=Path, required=True)
    parser.add_argument("--java-home", type=Path, required=True)
    args = parser.parse_args()
    host_signer = inspect(args.host, HOST, args.build_tools, args.java_home)
    control_signer = inspect(args.control, ORBIT, args.build_tools, args.java_home)
    require(host_signer == control_signer, "launcher and control signers differ")
    with zipfile.ZipFile(args.host) as launcher, zipfile.ZipFile(args.control) as sample:
        for archive in (launcher, sample):
            require(len(set(archive.namelist())) == len(archive.namelist()), "duplicate package entries")
            require([p for p in archive.namelist() if p.endswith(".dex")] == ["classes.dex"], "unexpected DEX")
        require([p for p in launcher.namelist() if p.startswith("assets/")] == ["assets/orbit.apk"],
                "only the built-in test APK belongs in assets")
        require(launcher.read("assets/orbit.apk") == args.control.read_bytes(), "embedded APK differs")
        require(launcher.read(NATIVE) == sample.read(NATIVE), "different native code for the two paths")
        descriptor = ("L" + ACTIVITY.replace(".", "/") + ";").encode()
        require(descriptor in sample.read("classes.dex") and descriptor not in launcher.read("classes.dex"),
                "the test activity must come exclusively from the control APK")
        require(sample.getinfo("classes.dex").file_size <= 1024 * 1024 and
                args.control.stat().st_size <= 8 * 1024 * 1024, "sample exceeds the loader size limit")
    print("Verified both APKs, signed control identity, process declarations and offline permissions.")


if __name__ == "__main__":
    main()
