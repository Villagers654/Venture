"""Run ordinary URL calls through the same converter and framework as an app."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/dex"))
from convert_apk import build_tools, java_path, java_tool

framework = sys.argv[1]
with tempfile.TemporaryDirectory(prefix="venture-http-rewrite-") as temp:
    work = Path(temp)
    classes = work / "classes"
    source, rewritten = work / "fixture.jar", work / "rewritten.jar"
    subprocess.run([java_tool("javac"), "--release", "21", "-encoding", "UTF-8", "-cp", framework,
                    "-d", str(classes), str(ROOT / "tests/java/AndroidHttpTest.java")], check=True)
    subprocess.run([java_tool("jar"), "--create", "--file", str(source), "-C", str(classes), "."], check=True)
    tools = os.pathsep.join([java_path(build_tools()), str(ROOT / ".deps/asm/*")])
    subprocess.run([java_tool("java"), "-cp", tools, "com.venture.dex.Rewrite", str(source), str(rewritten),
                    str(work / "census.tsv"), framework], check=True)
    subprocess.run([java_tool("java"), "-Xverify:all", "-cp", os.pathsep.join([framework, str(rewritten)]),
                    "android.net.AndroidHttpTest"], check=True)
