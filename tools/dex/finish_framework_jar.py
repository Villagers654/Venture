"""Rewrites venture-framework.jar in place: every entry deflated at level 9,
Android's framework resources reduced to the display's density, and Android's
default wallpapers dropped.

Density: the framework draws at 320 dpi (xhdpi, Configuration.densityDpi).
aapt2 optimize --target-densities keeps, for every drawable, the variant
Android would pick at that density (the closest, preferring larger) and
removes the others from the files and the resource table alike, so resource
lookups resolve exactly as before at 320 dpi. A context made for another
density scales the kept bitmap, as Android does for a missing density.

Wallpapers (8.3 MB of photographs) are private framework resources
(com.android.internal.R.drawable.default_wallpaper) that only the system's
wallpaper service reads, and Venture has none; an app naming them gets
Resources.NotFoundException, as for any missing system resource.

Usage: finish_framework_jar.py JAR [--aapt2 AAPT2]"""
import argparse
import subprocess
import tempfile
import zipfile
from pathlib import Path

RESOURCES = "venture/android-32/"
DROPPED = ("/default_wallpaper.png",)
DENSITY = "xhdpi"


def optimized_resources(source: zipfile.ZipFile, aapt2: Path) -> dict[str, bytes]:
    """The framework resources after aapt2 optimize, by jar entry name."""
    with tempfile.TemporaryDirectory(prefix="framework-res-") as temp:
        temp = Path(temp)
        (temp / "AndroidManifest.xml").write_text('<manifest package="venture.resources"/>\n', encoding="utf-8")
        subprocess.run([str(aapt2), "link", "-o", str(temp / "manifest.apk"), "--manifest",
                        str(temp / "AndroidManifest.xml")], check=True)
        with zipfile.ZipFile(temp / "manifest.apk") as manifest, zipfile.ZipFile(temp / "in.apk", "w") as apk:
            apk.writestr("AndroidManifest.xml", manifest.read("AndroidManifest.xml"))
            for info in source.infolist():
                if info.filename.startswith(RESOURCES) and not info.is_dir():
                    apk.writestr(info.filename.removeprefix(RESOURCES), source.read(info),
                                 compress_type=zipfile.ZIP_STORED)
        subprocess.run([str(aapt2), "optimize", "--target-densities", DENSITY, "-o", str(temp / "out.apk"),
                        str(temp / "in.apk")], check=True)
        with zipfile.ZipFile(temp / "out.apk") as apk:
            return {RESOURCES + name: apk.read(name) for name in apk.namelist()
                    if name == "resources.arsc" or name.startswith("res/")}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("jar", type=Path)
    parser.add_argument("--aapt2", type=Path, help="reduce the framework resources to one density")
    args = parser.parse_args()
    jar = args.jar
    temp = jar.with_name(jar.name + ".tmp")
    with zipfile.ZipFile(jar) as source, zipfile.ZipFile(temp, "w") as out:
        resources = optimized_resources(source, args.aapt2) if args.aapt2 else None
        for info in source.infolist():
            name = info.filename
            if name.startswith(RESOURCES + "res/") and name.endswith(DROPPED):
                continue
            if resources is not None and name.startswith(RESOURCES) and not info.is_dir():
                if name not in resources:
                    continue
                data = resources[name]
            else:
                data = source.read(info)
            entry = zipfile.ZipInfo(name, info.date_time)
            entry.external_attr = info.external_attr
            entry.compress_type = zipfile.ZIP_DEFLATED if info.compress_type != zipfile.ZIP_STORED else zipfile.ZIP_STORED
            out.writestr(entry, data, compresslevel=9)
        if resources is not None and not resources.keys() <= set(source.namelist()):
            raise SystemExit("aapt2 optimize renamed framework resources")
    temp.replace(jar)


if __name__ == "__main__":
    main()
