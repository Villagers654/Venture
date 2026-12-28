"""Check first-use JAR storage, neighboring names and preserved entry bytes."""
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path


packager = Path(__file__).resolve().parents[2] / "tools/dex/finish_framework_jar.py"
startup = (
    "META-INF/MANIFEST.MF",
    "android/graphics/Paint.class",
    "android/graphics/Paint$Style.class",
    "android/graphics/TextWidths.class",
    "android/graphics/Typeface.class",
    "android/graphics/Xfermode.class",
    "android/graphics/PorterDuffXfermode.class",
)
neighbors = ("android/graphics/Canvas.class", "android/text/TextPaint.class")

with zipfile.ZipFile(sys.argv[1]) as framework:
    for name in startup:
        assert framework.getinfo(name).compress_type == zipfile.ZIP_STORED, name
    for name in neighbors:
        assert framework.getinfo(name).compress_type == zipfile.ZIP_DEFLATED, name

# Exercise ambiguous names and already-stored resources independently of
# which classes and density variants happen to ship in this build.
nested = "android/graphics/Typeface$Scaled$Sample.class"
other = (
    "android/graphics/PaintFlagsDrawFilter.class",
    "android/graphics/PorterDuff.class",
    *neighbors,
    "venture/android-32/res/raw/Paint.class",
)
stored = "venture/android-32/resources.arsc"

with tempfile.TemporaryDirectory() as temp:
    jar = Path(temp) / "framework.jar"
    payloads = {name: name.encode() * 32 for name in (*startup, nested, *other, stored)}
    with zipfile.ZipFile(jar, "w", compression=zipfile.ZIP_DEFLATED) as out:
        for name, data in payloads.items():
            out.writestr(name, data, compress_type=zipfile.ZIP_STORED if name == stored else zipfile.ZIP_DEFLATED)

    subprocess.run([sys.executable, "-B", str(packager), str(jar)], check=True)
    with zipfile.ZipFile(jar) as result:
        assert result.namelist() == list(payloads)
        for name, data in payloads.items():
            assert result.read(name) == data, name
            expected = zipfile.ZIP_DEFLATED if name in other else zipfile.ZIP_STORED
            assert result.getinfo(name).compress_type == expected, name
