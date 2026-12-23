#!/usr/bin/env python3
"""Build a redistributable runtime from the pinned JDK; retain all applicable notices."""
import argparse
import io
import re
import shutil
import subprocess
import tempfile
import zipfile
from collections import defaultdict
from pathlib import Path
from convert_apk import DEPS, java_tool

# r2-java outputs/external_type_union.json: java.util.logging and sun.misc
# {Unsafe,Signal,SignalHandler}. java.xml supports framework resource parsers.
# java.desktop backs the framework's android.graphics Bitmap/BitmapFactory/Paint
# (java.awt.image, javax.imageio, java.awt.Font); the JVM runs it headless.
# java.sql: Android's API has java.sql and javax.sql, and games reach them (Gson's
# date adapters load java.sql.Time and Timestamp); jlink adds java.transaction.xa.
# jdk.crypto.ec: JDK 21's SunEC provider (merged into java.base only in JDK 22). Without it
# JSSE offers no ECDHE group, no ECDHE suite and no ECDSA signature, so Google, Firebase and most
# CDN servers answer every HTTPS ClientHello with handshake_failure (issue 168), and Android API
# EC KeyPairGenerator, KeyAgreement and Signature algorithms are missing. Dev runs use the full
# JDK, so only the shipped JRE showed it.
# java.management and jdk.management: SystemClock.currentThreadTimeMillis and
# Debug.threadCpuTimeNanos read the thread's CPU time through ThreadMXBean. Without them
# Vampire Survivors VR's ad SDK quit at start on NoClassDefFoundError ManagementFactory.
# 4XVR's SMB transport needs java.rmi.UnmarshalException to connect to a NAS (issue 197).
# The optional OpenJFX WebKit engine uses java.net.http, jdk.jsobject and jdk.xml.dom.
MODULES = "java.base,java.logging,java.xml,java.desktop,java.sql,java.rmi,java.management,jdk.management,jdk.crypto.ec,jdk.charsets,jdk.unsupported,java.net.http,jdk.jsobject,jdk.xml.dom"
# java.desktop is mostly Swing, printing, sound and applets, which nothing here
# uses (Android has none of them). Their classes leave the image unless a kept
# class names them, directly or as a class-name string, or the module provides
# a service with them; every package keeps at least one class, as the module
# descriptor requires. A kept class therefore never meets a missing one.
UNUSED_DESKTOP = ("javax.swing", "com.sun.java.swing", "com.sun.swing", "sun.swing", "javax.print", "sun.print",
                  "javax.sound", "com.sun.media.sound", "java.applet", "sun.applet")


def unused_desktop_classes(jmods: Path) -> list[str]:
    """java.desktop's classes in UNUSED_DESKTOP packages that no kept class reaches, as jlink resource paths."""
    jmod = jmods / "java.desktop.jmod"
    listing = subprocess.run([java_tool("jdeps"), "--multi-release", "21", "-verbose:class", "--module-path", str(jmods),
                              "-m", "java.desktop"], check=True, capture_output=True, text=True).stdout
    deps = defaultdict(set)
    for line in listing.splitlines():
        match = re.match(r"\s+(\S+)\s+->\s+(\S+)\s", line)
        if match:
            deps[match.group(1)].add(match.group(2))
    description = subprocess.run([java_tool("jmod"), "describe", str(jmod)], check=True, capture_output=True,
                                 text=True).stdout.splitlines()
    providers = {name for line in description if line.startswith("provides ")
                 for name in line.split(" with ", 1)[1].split()}
    classes = {}
    with zipfile.ZipFile(io.BytesIO(jmod.read_bytes()[4:])) as archive:  # a jmod is a zip after a 4-byte magic
        for name in archive.namelist():
            if name.startswith("classes/") and name.endswith(".class") and not name.endswith("module-info.class"):
                classes[name[8:-6].replace("/", ".")] = archive.read(name)

    def unused(name):
        return any(name == p or name.startswith(p + ".") for p in UNUSED_DESKTOP)
    named = re.compile(rb"((?:" + rb"|".join(re.escape(p.encode()) for p in UNUSED_DESKTOP) + rb")\.[A-Za-z0-9_.$]+)")

    def close(keep):
        work = list(keep)
        while work:
            name = work.pop()
            reached = set(deps.get(name, ())) | {name.split("$")[0]}
            reached |= {m.group(1).decode() for m in named.finditer(classes[name])}
            for other in reached:
                if other in classes and other not in keep:
                    keep.add(other)
                    work.append(other)
        return keep
    keep = close({name for name in classes if not unused(name)} | (providers & classes.keys()))
    for package in sorted({name.rsplit(".", 1)[0] for name in classes}):
        if not any(name.rsplit(".", 1)[0] == package for name in keep):
            keep = close(keep | {min((len(classes[n]), n) for n in classes if n.rsplit(".", 1)[0] == package)[1]})
    return ["/java.desktop/" + name.replace(".", "/") + ".class" for name in sorted(classes.keys() - keep)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--jdk", type=Path, default=DEPS / "jdk",
                        help="the JDK whose modules make the runtime (another platform's, same release, to cross-link)")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="jre-") as temp:
        # Thousands of paths: an argument file keeps them off the command line.
        options = Path(temp) / "exclude.txt"
        # JavaSound's native library goes with its classes.
        options.write_text("--exclude-resources=" + ",".join(unused_desktop_classes(args.jdk / "jmods")) + "\n"
                           "--exclude-files=**jsound*\n", encoding="utf-8")
        subprocess.run([java_tool("jlink"), "--module-path", str(args.jdk / "jmods"), "--add-modules", MODULES,
                        "--strip-debug", "--no-header-files", "--no-man-pages", "@" + str(options),
                        "--output", str(args.output)], check=True)
    # jlink supplies legal/<module>; retain distribution-level notices as well.
    for name in ("NOTICE", "LICENSE", "ADDITIONAL_LICENSE_INFO", "ASSEMBLY_EXCEPTION"):
        source = args.jdk / name
        if source.exists():
            shutil.copy2(source, args.output / name)
    (args.output / "venture-modules.txt").write_text(MODULES + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
