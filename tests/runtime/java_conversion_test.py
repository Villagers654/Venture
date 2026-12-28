"""Real DEX -> dex2jar -> ASM -> HotSpot behavior and strict-cache tests."""
import json
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/dex"))
from dex_surface import Dex, read_apk
from convert_apk import DEPS, build_tools, convert, driver_command, java_environment, java_tool, java_path
from cache_lock import filesystem_path
import stage_runtime




@unittest.skipUnless((DEPS / "jdk/bin").exists(), "run python tools/bootstrap.py --jdk")
class ConversionTest(unittest.TestCase):




    def test_large_method_with_wide_argument_fits_small_heap(self):
        # Each result is read twice, so aggregation cannot inline the chain.
        # Stock dex2jar exhausts this heap in SimpleLiveAnalyze.merge.
        self.check_large_method(3000, "64m", "return offset - x + rounds;", """
    if (test.run(offset, 1) != offset - 3000) throw new AssertionError();""")

    def test_large_method_loop_and_handler(self):
        self.check_large_method(1100, "256m", """
    try {
      for (int i = 0; i < rounds; i++) {
        if (i == 1) throw new IllegalArgumentException();
        x = next(x, x);
      }
    } catch (IllegalArgumentException e) { return offset + x; }
    return offset - x;""", """
    if (test.run(offset, 1) != offset - 1102 || test.run(offset, 3) != offset + 1102)
      throw new AssertionError();""")

    def check_large_method(self, count, heap, body, check):
        with tempfile.TemporaryDirectory(prefix="java-large-", dir=ROOT / "build") as temp:
            root = Path(temp)
            source = root / "Large.java"
            chain = "    x = next(x, x);\n" * count
            source.write_text(f"""public class Large {{
  int bias = 1;
  static int next(int a, int b) {{ return a == b ? a + 1 : -1; }}
  long run(long offset, int rounds) {{
    int x = bias;
{chain}
    {body}
  }}
  public static void main(String[] args) {{
    Large test = new Large();
    long offset = 1L << 40;
    {check}
  }}
}}""", encoding="utf-8")
            subprocess.run([java_tool("javac"), "-Xlint:-options", "--release", "8", str(source)], check=True)
            with zipfile.ZipFile(root / "input.jar", "w") as jar:
                jar.write(root / "Large.class", "Large.class")
            libs = str(DEPS / "dex2jar/lib/*")
            subprocess.run([java_tool("java"), "-cp", libs, "com.android.dx.command.Main", "--dex",
                            "--output=classes.dex", "input.jar"], cwd=root, check=True)
            cp = os.pathsep.join([java_path(build_tools()), java_path(DEPS / "asm/asm.jar"), libs])
            log = subprocess.check_output([java_tool("java"), "-Xmx" + heap, "-cp", cp, "com.venture.dex.Convert",
                                           "classes.dex", "output.jar", "errors.tsv"], cwd=root, timeout=60)
            self.assertIn(b"linear scan registers: LLarge;->run", log)
            self.assertEqual((root / "errors.tsv").read_text(), "")
            subprocess.run([java_tool("java"), "-Xverify:all", "-cp", "output.jar", "Large"],
                           cwd=root, check=True)

    def test_array_handlers_and_lock_cleanup(self):
        with tempfile.TemporaryDirectory(prefix="array-handlers-", dir=ROOT / "build") as temp:
            root = Path(temp)
            classes = root / "classes"
            cases = ("ArrayHandlers", "ArrayLoops", "ValueConstants")
            sources = [java_path(ROOT / f"tests/java/{name}.java") for name in cases]
            tools = build_tools()

            def run(*args):
                subprocess.run(args, cwd=root, check=True, timeout=60, env=java_environment())

            run(java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", java_path(classes), *sources)
            for name in cases:
                run(java_tool("java"), "-Xverify:all", "-cp", java_path(classes), name)
            for flags in ([], ["--no-optimize"]):
                with self.subTest(flags=flags):
                    dex = root / "classes.dex"
                    run(java_tool("java"), "-cp", java_path(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                        "--dex", "--min-sdk-version=26", *flags, "--output=" + java_path(dex), java_path(classes))
                    apk = root / "fixture.apk"
                    with zipfile.ZipFile(apk, "w") as archive:
                        archive.write(dex, "classes.dex")
                    dest, report = convert(apk, "com.venture.arrayhandlers", root / "cache", tool_dir=tools)
                    self.assertTrue(report["ready"], report["failures"])
                    self.assertTrue(report["identity"]["translation"]["expressions"])
                    self.assertTrue(report["identity"]["translation"]["constants"])
                    for name in cases:
                        run(java_tool("java"), "-Xverify:all", "-cp", java_path(dest / "app.jar"), name)
                    cached, _ = convert(apk, "com.venture.arrayhandlers", root / "cache", tool_dir=tools)
                    self.assertEqual(cached, dest)

    def test_archive_output_format_order_and_failed_publication(self):
        with tempfile.TemporaryDirectory(prefix="jar-output-", dir=ROOT / "build") as temp:
            src = ROOT / "tools/dex/rewriter"
            sources = [src / name for name in ("ApkCache.java", "DexSurface.java", "ConvertOutput.java")]
            sources.append(ROOT / "tests/java/ConvertOutputTest.java")
            subprocess.run([java_tool("javac"), "--release", "21", "-encoding", "UTF-8", "-d", java_path(temp),
                            *map(java_path, sources)], check=True, env=java_environment())
            subprocess.run([java_tool("java"), "-cp", java_path(temp), "com.venture.dex.ConvertOutputTest",
                            java_path(Path(temp) / "output")], check=True, env=java_environment())

    def test_multidex_keeps_cross_dex_linkage_and_native_declarations(self):
        with tempfile.TemporaryDirectory(prefix="java-multidex-", dir=ROOT / "build") as temp:
            root = Path(temp)
            (root / "First.java").write_text('''public class First {
  public static void main(String[] args) { if (Second.value() != 42) throw new AssertionError(); }
}''', encoding="utf-8")
            (root / "Second.java").write_text('''public class Second {
  public native int nativeMethod(long input);
  public static int value() { return 42; }
}''', encoding="utf-8")
            subprocess.run([java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(root),
                            str(root / "First.java"), str(root / "Second.java")], check=True)
            apk = root / "multidex.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                for index, cls in enumerate(("First", "Second")):
                    source = root / (cls + ".jar")
                    with zipfile.ZipFile(source, "w") as jar:
                        jar.write(root / (cls + ".class"), cls + ".class")
                    dex = root / ("classes" + (str(index + 1) if index else "") + ".dex")
                    subprocess.run([java_tool("java"), "-cp", str(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                                    "--dex", "--output=" + str(dex), str(source)], check=True)
                    archive.write(dex, dex.name)
            dest, report = convert(apk, "com.venture.multidex", root / "cache")
            self.assertTrue(report["ready"], report["failures"])
            # The Java driver's DEX census and identity match the Python parser's.
            with zipfile.ZipFile(apk) as archive:
                _, classes, natives, dexsha = read_apk(archive)
            self.assertEqual((report["dex_sha256"], report["dex_classes"], report["dex_natives"]),
                             (dexsha, len(classes), len(natives)))
            self.assertEqual(report["jar_classes"], 2)
            self.assertEqual(report["jar_natives"], 1)
            raw = Path(report["translation_report"]).parent
            self.assertEqual((raw / "conversion.log").read_text().count("phases parse="), 2)
            self.assertEqual(sorted(p.name for p in raw.glob("*.errors.tsv")), ["classes.dex.errors.tsv", "classes2.dex.errors.tsv"])
            self.assertEqual(list(raw.glob("*.jar")), [raw / "app.jar"])
            with zipfile.ZipFile(raw / "app.jar") as archive:
                self.assertEqual(archive.namelist(), ["First.class", "Second.class"])
            subprocess.run([java_tool("java"), "-Xverify:all", "-cp", java_path(dest / "app.jar"), "First"], check=True)

    def test_conversion_verification_rewrites_behavior_and_cache(self):
        with tempfile.TemporaryDirectory(prefix="java-conversion-", dir=ROOT / "build") as temp:
            root = Path(temp)
            source = root / "ConversionFixture.java"
            source.write_text('''
import java.lang.annotation.*;
import java.lang.reflect.*;
@Retention(RetentionPolicy.RUNTIME) @interface Mark { String value(); }
interface DefaultMethod { default int value() { return 41; } }
@Mark("retained") public class ConversionFixture implements DefaultMethod {
  static { if (!"run".equals(System.getProperty("fixture.init"))) throw new AssertionError("initializer executed during verification"); }
  public native long nativeInstance(int x, float y, String z);
  public static native boolean nativeStatic(long x);
  public synchronized int arithmetic(int input) {
    int[] array = {3,4,5};
    try { if (input == 0) throw new IllegalArgumentException(); return array[input] + value(); }
    catch (IllegalArgumentException e) { return 7; }
  }
  // Kotlin's step-2 iteration over alternating header names and values (#251).
  static int pairs(int last, String... headers) {
    int i = 0;
    if (i > last) return 0;
    do {
      if (headers[i].isEmpty() || headers[i + 1].isEmpty()) throw new AssertionError();
      if (i == last) return i / 2 + 1;
      i += 2;
    } while (true);
  }
  static int compare(int n) {
    int zero = 0;
    return (zero < n ? 1 : 0) | (zero <= n ? 2 : 0) | (zero > n ? 4 : 0) | (zero >= n ? 8 : 0);
  }
  public static void loads(String path) {
    System.loadLibrary(path); System.load(path);
    Runtime.getRuntime().loadLibrary(path); Runtime.getRuntime().load(path);
  }
  public static Object reflect(Method method, Object target, Object[] args) throws Exception { return method.invoke(target,args); }
  public static void main(String[] args) throws Exception {
    if (pairs(-1) != 0 || pairs(0, "a", "b") != 1 || pairs(2, "a", "b", "c", "d") != 2)
      throw new AssertionError("header pairs");
    if (compare(-1) != 12 || compare(0) != 10 || compare(1) != 3) throw new AssertionError("zero comparison");
    ConversionFixture fixture = new ConversionFixture();
    if (fixture.arithmetic(0)!=7 || fixture.arithmetic(1)!=45 || fixture.value()!=41) throw new AssertionError("behavior mismatch");
    if (!ConversionFixture.class.getAnnotation(Mark.class).value().equals("retained")) throw new AssertionError("annotation lost");
    Method nativeMethod=ConversionFixture.class.getDeclaredMethod("nativeInstance",int.class,float.class,String.class);
    if (!Modifier.isNative(nativeMethod.getModifiers())) throw new AssertionError("native flag lost");
    if (!reflect(String.class.getMethod("length"), "abc", new Object[0]).equals(3)) throw new AssertionError("reflection rewrite");
    if (!System.mapLibraryName("main").equals("libmain.so")) throw new AssertionError("Android library name");
  }
}
''', encoding="utf-8")
            classes = root / "classes"
            subprocess.run([java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(classes), str(source)], check=True)
            dex = root / "classes.dex"
            subprocess.run([java_tool("java"), "-cp", str(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                            "--dex", "--min-sdk-version=26", "--output=" + str(dex), str(classes)], check=True)
            apk = root / "fixture.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                archive.write(dex, "classes.dex")
            tool_dir = build_tools()
            dest, report = convert(apk, "com.venture.fixture", root / "cache", tool_dir=tool_dir)
            self.assertTrue(report["ready"], json.dumps(report["failures"], indent=2))
            self.assertEqual(report["jar_classes"], 3)
            self.assertEqual(report["jar_natives"], 2)
            self.assertGreaterEqual(report["rewrites"], 5)
            # Independently generate a ready cache under the released pipeline
            # identity. A Venture conversion must choose a new linked artifact.
            import shutil
            legacy_tools = root / "legacy/dex/classes"
            shutil.copytree(tool_dir, legacy_tools)
            driver = root / "ApkCache.java"
            legacy_pipeline = "dex2jar-2.4/asm-9.8/qp-2"  # rebrand: legacy cache fixture
            legacy_source = (ROOT / "tools/dex/rewriter/ApkCache.java").read_text().replace("dex2jar-2.4/asm-9.8/venture-3", legacy_pipeline)
            legacy_source = legacy_source.replace("deps = tools.getParent().getParent();", 'deps = Path.of(System.getenv("VENTURE_LEGACY_TEST_DEPS"));')
            driver.write_text(legacy_source, encoding="utf-8")
            subprocess.run([java_tool("javac"), "--release", "21", "-cp", java_path(legacy_tools), "-d", java_path(legacy_tools), str(driver)], check=True)
            with patch.dict(os.environ, {"VENTURE_LEGACY_TEST_DEPS": str(DEPS)}):
                old_dest, old_report = convert(apk, "com.venture.fixture", root / "cache", tool_dir=legacy_tools)
            self.assertTrue(old_report["ready"])
            self.assertEqual(old_report["identity"]["pipeline"], legacy_pipeline)
            new_dest, new_report = convert(apk, "com.venture.fixture", root / "cache", tool_dir=tool_dir)
            self.assertNotEqual(new_dest, old_dest)
            self.assertEqual(new_report["identity"]["pipeline"], "dex2jar-2.4/asm-9.8/venture-3")
            with zipfile.ZipFile(new_dest / "app.jar") as jar:
                fixture_class = jar.read("ConversionFixture.class")
                self.assertIn(b"com/venture/runtime/NativeLoader", fixture_class)
                legacy_owner = b"com/questport/runtime/NativeLoader"  # rebrand: legacy cache fixture
                self.assertNotIn(legacy_owner, fixture_class)
            raw_report = Path(report["translation_report"])
            raw_stamp = raw_report.stat().st_mtime_ns
            # The verifier would already have failed if it ran <clinit>.
            cp = os.pathsep.join([java_path(dest / "app.jar"), java_path(tool_dir / "venture-java-bridge.jar")])
            subprocess.run([java_tool("java"), "-Xverify:all", "-Dfixture.init=run", "-cp", cp, "ConversionFixture"], check=True)
            stamp = (dest / "app.jar").stat().st_mtime_ns
            _, cached = convert(apk, "com.venture.fixture", root / "cache", tool_dir=tool_dir)
            self.assertTrue(cached["ready"])
            self.assertEqual(stamp, (dest / "app.jar").stat().st_mtime_ns)
            # Changed compiler metadata gets its own artifact while an earlier
            # JAR is still open (Windows rejects replacement of an open JAR).
            metadata = root / "empty.hierarchy.tsv"
            metadata.write_text("", encoding="utf-8")
            with (dest / "app.jar").open("rb"):
                other, other_report = convert(apk, "com.venture.fixture", root / "cache",
                                               tool_dir=tool_dir, hierarchy=[metadata])
                self.assertTrue(other_report["ready"])
                self.assertTrue(other_report["translation_cache_hit"])
                self.assertEqual(other_report["translation_report"], str(raw_report))
                self.assertEqual(raw_stamp, raw_report.stat().st_mtime_ns)
                self.assertNotEqual(other, dest)
                self.assertEqual(stamp, (dest / "app.jar").stat().st_mtime_ns)
            again, _ = convert(apk, "com.venture.fixture", root / "cache", tool_dir=tool_dir)
            self.assertEqual(again, dest)
            with patch.dict(os.environ, {"JDK_JAVA_OPTIONS": "--venture-invalid-option", "_JAVA_OPTIONS": "-Xverify:none"}):
                isolated, isolated_report = convert(apk, "com.venture.fixture", root / "cache", force=True, tool_dir=tool_dir)
            self.assertTrue(isolated_report["ready"], isolated_report["failures"])
            self.assertNotEqual(isolated, dest)
            # Two forced publications while a real JVM holds the earlier JAR:
            # both succeed, and neither replaces that JVM's immutable generation.
            holder_source = root / "Holder.java"
            holder_source.write_text('''
public class Holder {
  public static void main(String[] args) throws Exception {
    try (var jar = new java.util.jar.JarFile(args[0])) {
      jar.getInputStream(jar.getJarEntry("ConversionFixture.class")).readAllBytes();
      System.out.println("held"); System.out.flush(); System.in.read();
      if (jar.getJarEntry("ConversionFixture.class") == null) throw new AssertionError();
    }
  }
}
''', encoding="utf-8")
            subprocess.run([java_tool("javac"), "-d", str(root / "holder"), str(holder_source)], check=True)
            with subprocess.Popen([java_tool("java"), "-Xverify:all", "-cp", str(root / "holder"),
                                   "Holder", str(dest / "app.jar")], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as holder:
                try:
                    self.assertEqual(holder.stdout.readline().strip(), "held")
                    command = [sys.executable, str(ROOT / "tools/dex/convert_apk.py"), str(apk),
                               "--package", "com.venture.fixture", "--cache", str(root / "cache"), "--force"]
                    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as first, \
                         subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as second:
                        outputs = [first.communicate(timeout=90), second.communicate(timeout=90)]
                        self.assertEqual(first.returncode, 0, outputs[0])
                        self.assertEqual(second.returncode, 0, outputs[1])
                        jars = [Path(json.loads(stdout.strip().splitlines()[-1])["jar"]) for stdout, _ in outputs]
                        self.assertNotEqual(jars[0], jars[1])
                        self.assertNotIn(dest / "app.jar", jars)
                    self.assertEqual(stamp, (dest / "app.jar").stat().st_mtime_ns)
                finally:
                    holder.communicate(input="\n", timeout=30)
                self.assertEqual(holder.returncode, 0)
            dest, _ = convert(apk, "com.venture.fixture", root / "cache", tool_dir=tool_dir)
            # A corrupted JAR is never accepted by a cached ready report.
            (dest / "app.jar").write_bytes(b"bad cache")
            repaired_dest, repaired = convert(apk, "com.venture.fixture", root / "cache", tool_dir=tool_dir)
            self.assertTrue(repaired["ready"])
            self.assertNotEqual(repaired_dest, dest)
            self.assertTrue(zipfile.is_zipfile(repaired_dest / "app.jar"))
            dest = repaired_dest
            probe = Path(os.environ.get("VENTURE_CONVERSION_PROBE", ROOT / "build/windows-release/bin/venture_java_conversion_probe.exe"))
            if probe.exists():
                # The runtime's subprocess entry also isolates the driver JVM
                # from launcher-wide Java option injection.
                env = {**os.environ, "JDK_JAVA_OPTIONS": "--venture-invalid-option", "_JAVA_OPTIONS": "-Xverify:none"}
                result = subprocess.run([str(probe), java_tool("java"), java_path(tool_dir), str(apk), str(root / "cache")],
                                        check=True, capture_output=True, text=True, env=env)
                response = json.loads(result.stdout.strip().splitlines()[-1])
                self.assertEqual(filesystem_path(response["app_jar"]), dest / "app.jar")

    def test_app_class_in_a_java_package_is_deferred(self):
        # ART loads app classes in java.* packages (Stremio's libVLC ships java.awt
        # Blu-ray classes); HotSpot refuses them, which defers them like missing linkage.
        with tempfile.TemporaryDirectory(prefix="java-prohibited-", dir=ROOT / "build") as temp:
            root = Path(temp)
            source = root / "java" / "awt" / "BDArea.java"
            source.parent.mkdir(parents=True)
            source.write_text("package java.awt; public class BDArea {}", encoding="utf-8")
            subprocess.run([java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(root / "classes"), str(source)], check=True)
            jar = root / "prohibited.jar"
            with zipfile.ZipFile(jar, "w") as archive:
                archive.write(root / "classes" / "java" / "awt" / "BDArea.class", "java/awt/BDArea.class")
            dex = root / "classes.dex"
            subprocess.run([java_tool("java"), "-cp", str(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                            "--dex", "--core-library", "--min-sdk-version=26", "--output=" + str(dex), str(jar)], check=True)
            apk = root / "prohibited.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                archive.write(dex, "classes.dex")
            _, report = convert(apk, "com.venture.prohibited", root / "cache")
            self.assertFalse(report["ready"])
            self.assertTrue(report["translation_complete"], report["failures"])
            self.assertTrue(any(f.get("kind") == "java.lang.SecurityException" for f in report["failures"]))

    def test_repackaged_handler_catches_package_private_exception(self):
        with tempfile.TemporaryDirectory(prefix="java-catch-", dir=ROOT / "build") as temp:
            root = Path(temp)
            (root / "a").mkdir()
            error = root / "a/Hidden.java"
            error.write_text("package a; public class Hidden extends RuntimeException {}")
            main = root / "Main.java"
            main.write_text("""public class Main {
                public static void main(String[] args) {
                    try { a.Parser.parse(); } catch (a.Hidden expected) { return; }
                    throw new AssertionError();
                }
            }""")
            parser = root / "a/Parser.java"
            parser.write_text("package a; public class Parser { public static void parse() { throw new Hidden(); } }")
            javac = [java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(root)]
            subprocess.run(javac + [str(error), str(parser), str(main)], check=True)
            error.write_text("package a; class Hidden extends RuntimeException {}")
            subprocess.run(javac + [str(error)], check=True)
            apk = root / "catch.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                for name, files in [("classes", ["a/Hidden", "a/Parser"]), ("classes2", ["Main"])]:
                    source = root / (name + ".jar")
                    with zipfile.ZipFile(source, "w") as jar:
                        for cls in files:
                            jar.write(root / (cls + ".class"), cls + ".class")
                    dex = root / (name + ".dex")
                    subprocess.run([java_tool("java"), "-cp", str(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                                    "--dex", "--min-sdk-version=26", "--output=" + str(dex), str(source)], check=True)
                    archive.write(dex, dex.name)
            dest, report = convert(apk, "com.venture.catchtest", root / "cache")
            self.assertTrue(report["ready"], report["failures"])
            subprocess.run([java_tool("java"), "-Xverify:all", "-cp", java_path(dest / "app.jar"), "Main"], check=True)

    def test_app_class_extending_inaccessible_app_class_is_deferred(self):
        # As on ART, an app class whose app superclass it cannot access fails only when it is reached.
        with tempfile.TemporaryDirectory(prefix="java-access-", dir=ROOT / "build") as temp:
            root = Path(temp)
            (root / "a").mkdir()
            (root / "b").mkdir()
            (root / "a/Base.java").write_text("package a; public abstract class Base {}", encoding="utf-8")
            (root / "b/Sub.java").write_text("package b; public class Sub extends a.Base {}", encoding="utf-8")
            javac = [java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(root)]
            subprocess.run(javac + [str(root / "a/Base.java"), str(root / "b/Sub.java")], check=True)
            (root / "a/Base.java").write_text("package a; abstract class Base {}", encoding="utf-8")
            subprocess.run(javac + [str(root / "a/Base.java")], check=True)
            classes = root / "classes.jar"
            with zipfile.ZipFile(classes, "w") as archive:
                for name in ("a/Base.class", "b/Sub.class"):
                    archive.write(root / name, name)
            dex = root / "classes.dex"
            subprocess.run([java_tool("java"), "-cp", str(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                            "--dex", "--min-sdk-version=26", "--output=" + str(dex), str(classes)], check=True)
            apk = root / "access.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                archive.write(dex, "classes.dex")
            _, report = convert(apk, "com.venture.access", root / "cache")
            self.assertFalse(report["ready"])
            self.assertTrue(report["translation_complete"], report["failures"])
            self.assertTrue(any(f.get("kind") == "java.lang.IllegalAccessError" for f in report["failures"]))

    def test_app_class_extending_bundled_jdk_internal_class_is_deferred(self):
        # 4XVR bundles the JDK's XML classes. HotSpot resolves their package to its java.xml
        # module, which does not export it; ART uses the app's copy.
        with tempfile.TemporaryDirectory(prefix="java-module-", dir=ROOT / "build") as temp:
            root = Path(temp)
            base = root / "com/sun/org/apache/xerces/internal/dom/ElementNSImpl.java"
            base.parent.mkdir(parents=True)
            base.write_text("package com.sun.org.apache.xerces.internal.dom; public class ElementNSImpl {}", encoding="utf-8")
            (root / "app").mkdir()
            (root / "app/Element.java").write_text(
                "package app; public class Element extends com.sun.org.apache.xerces.internal.dom.ElementNSImpl {}", encoding="utf-8")
            subprocess.run([java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(root / "classes"),
                            str(base), str(root / "app/Element.java")], check=True)
            classes = root / "classes.jar"
            with zipfile.ZipFile(classes, "w") as archive:
                for name in ("com/sun/org/apache/xerces/internal/dom/ElementNSImpl.class", "app/Element.class"):
                    archive.write(root / "classes" / name, name)
            dex = root / "classes.dex"
            subprocess.run([java_tool("java"), "-cp", str(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                            "--dex", "--min-sdk-version=26", "--output=" + str(dex), str(classes)], check=True)
            apk = root / "module.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                archive.write(dex, "classes.dex")
            _, report = convert(apk, "com.venture.module", root / "cache")
            self.assertTrue(report["translation_complete"], report["failures"])
            self.assertTrue(any("superclass access check failed" in str(f.get("detail")) for f in report["failures"]),
                            report["failures"])

    def test_missing_external_class_never_publishes_ready_cache(self):
        with tempfile.TemporaryDirectory(prefix="java-missing-", dir=ROOT / "build") as temp:
            root = Path(temp)
            (root / "Missing.java").write_text("public class Missing extends External {}", encoding="utf-8")
            (root / "External.java").write_text("public class External {}", encoding="utf-8")
            subprocess.run([java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(root), str(root / "Missing.java"), str(root / "External.java")], check=True)
            dex = root / "classes.dex"
            partial_jar = root / "missing-classes.jar"
            with zipfile.ZipFile(partial_jar, "w") as archive:
                archive.write(root / "Missing.class", "Missing.class")
            subprocess.run([java_tool("java"), "-cp", str(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                            "--dex", "--min-sdk-version=26", "--output=" + str(dex), str(partial_jar)], check=True)
            apk = root / "missing.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                archive.write(dex, "classes.dex")
            _, report = convert(apk, "com.venture.missing", root / "cache")
            self.assertNotIn("blocking_failure", report)
            self.assertFalse(report["ready"])
            self.assertTrue(report["translation_complete"])
            _, cached = convert(apk, "com.venture.missing", root / "cache")
            self.assertFalse(cached["ready"])
            self.assertEqual(cached, report)
            self.assertTrue(any(f.get("kind") == "java.lang.NoClassDefFoundError" for f in report["failures"]))
            metadata = root / "sdk.hierarchy.tsv"
            metadata.write_text("External\tjava/lang/Object\t0\t\n", encoding="utf-8")
            ancestry_dest, with_ancestry = convert(apk, "com.venture.missing", root / "cache", hierarchy=[metadata])
            self.assertFalse(with_ancestry["ready"])
            self.assertTrue(any(f.get("kind") == "java.lang.NoClassDefFoundError" for f in with_ancestry["failures"]))
            self.assertNotEqual(with_ancestry["identity"], report["identity"])
            # Compiler metadata cannot masquerade as an executable implementation.
            with zipfile.ZipFile(ancestry_dest / "app.jar") as jar:
                self.assertNotIn("External.class", jar.namelist())
            framework = root / "framework.jar"
            with zipfile.ZipFile(framework, "w") as jar:
                jar.write(root / "External.class", "External.class")
            good, linked = convert(apk, "com.venture.missing", root / "cache", framework=[framework])
            self.assertTrue(linked["ready"], linked["failures"])
            self.assertTrue(linked["translation_cache_hit"])
            # Same framework pathname, different ancestry/access bytes: this
            # must reverify and fail, while keeping the good framework generation.
            (root / "External.java").write_text("public final class External {}", encoding="utf-8")
            subprocess.run([java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(root), str(root / "External.java")], check=True)
            with zipfile.ZipFile(framework, "w") as jar:
                jar.write(root / "External.class", "External.class")
            bad, invalid = convert(apk, "com.venture.missing", root / "cache", framework=[framework])
            self.assertNotEqual(bad, good)
            self.assertTrue(invalid["translation_cache_hit"])
            self.assertFalse(invalid["ready"])
            self.assertFalse(invalid["translation_complete"])
            self.assertTrue(any(f.get("kind") == "java.lang.IncompatibleClassChangeError" for f in invalid["failures"]))
            self.assertEqual(invalid["blocking_failure"]["kind"], "java.lang.IncompatibleClassChangeError")
            # Even a cache hit must include the error in the runtime result file.
            result_file = root / "result.json"
            args = [str(apk), "--package", "com.venture.missing", "--cache", str(root / "cache"),
                    "--framework", str(framework), "--result-file", str(result_file)]
            run = subprocess.run(driver_command(build_tools(), args), env=java_environment(), capture_output=True)
            self.assertEqual(run.returncode, 2, run.stderr)
            self.assertEqual(json.loads(result_file.read_text(encoding="utf-8"))["blocking_failure"],
                             invalid["blocking_failure"])
            # The runtime's per-package cache keeps only the generation in use:
            # each Venture update would otherwise leave another copy behind.
            runtime_cache = root / "runtime" / "com.venture.missing" / "7" / "java"
            (runtime_cache / ".conversion-old").mkdir(parents=True)
            first, _ = convert(apk, "com.venture.missing", runtime_cache)
            second, _ = convert(apk, "com.venture.missing", runtime_cache, hierarchy=[metadata])
            self.assertNotEqual(first, second)
            self.assertFalse(first.exists())
            self.assertTrue((second / "app.jar").is_file())
            self.assertFalse((runtime_cache / ".conversion-old").exists())
            self.assertEqual([p.name for p in (runtime_cache / "linked").iterdir()], [second.parent.name])
            # Shared caches (several packages, as the CLI allows) are left alone.
            self.assertTrue((bad / "app.jar").is_file() and (good / "app.jar").is_file())

    def test_unframeable_method_throws_at_the_missing_class_like_art(self):
        # Unreal's ProfilerAccessor merges types an older framework lacks: ART loads
        # the class and only the method throws when it runs; HotSpot needs frames.
        with tempfile.TemporaryDirectory(prefix="java-soft-", dir=ROOT / "build") as temp:
            root = Path(temp)
            (root / "Soft.java").write_text('''
public class Soft {
  public static int ok() { return 5; }
  public static Object pick(boolean c) {
    Object o;
    try { o = c ? new MissingA() : new MissingB(); } catch (RuntimeException e) { o = null; }
    return o;
  }
  // Lumenoir's OkHttp names android.net.ssl.EchConfigList only behind an SDK
  // check: ART runs the method and fails only the instruction that needs it.
  public static int gated(boolean newer, boolean c) {
    if (newer) { Object o = c ? new MissingA() : new MissingB(); return o.hashCode(); }
    return 7;
  }
}
class MissingA {} class MissingB {}
''', encoding="utf-8")
            (root / "Driver.java").write_text('''
public class Driver {
  public static void main(String[] a) {
    if (Soft.ok() != 5) throw new AssertionError("working method");
    try { Soft.pick(true); throw new AssertionError("no throw"); }
    catch (NoClassDefFoundError e) { System.out.println("missing " + e.getMessage()); }
    if (Soft.gated(false, true) != 7) throw new AssertionError("branch without the missing class");
    try { Soft.gated(true, false); throw new AssertionError("no throw on the missing class"); }
    catch (NoClassDefFoundError e) { System.out.println("gated " + e.getMessage()); }
  }
}
''', encoding="utf-8")
            classes = root / "classes"
            subprocess.run([java_tool("javac"), "-Xlint:-options", "--release", "8", "-d", str(classes),
                            str(root / "Soft.java"), str(root / "Driver.java")], check=True)
            partial = root / "soft.jar"
            with zipfile.ZipFile(partial, "w") as archive:
                archive.write(classes / "Soft.class", "Soft.class")
            dex = root / "classes.dex"
            subprocess.run([java_tool("java"), "-cp", str(DEPS / "dex2jar/lib/*"), "com.android.dx.command.Main",
                            "--dex", "--min-sdk-version=26", "--output=" + str(dex), str(partial)], check=True)
            apk = root / "soft.apk"
            with zipfile.ZipFile(apk, "w") as archive:
                archive.write(dex, "classes.dex")
            dest, report = convert(apk, "com.venture.soft", root / "cache")
            self.assertEqual([f["stage"] for f in report["failures"]], ["frames", "frames"])
            driver = root / "driver"
            driver.mkdir()
            (driver / "Driver.class").write_bytes((classes / "Driver.class").read_bytes())
            run = subprocess.run([java_tool("java"), "-cp", os.pathsep.join([java_path(dest / "app.jar"), java_path(driver)]), "Driver"],
                                 capture_output=True, text=True, env=java_environment())
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("missing Missing", run.stdout)
            self.assertIn("gated MissingB", run.stdout)


if __name__ == "__main__":
    unittest.main()
