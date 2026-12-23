"""The redistributed JRE (tools/dex/make_jre.py) must contain every JDK module the framework imports.

Dev runs use the full JDK, so a missing module only fails in the release layout (NoClassDefFoundError)."""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FRAMEWORK = ROOT / "src/runtime/java/framework"
# Package prefix -> owning JDK module, for the JDK packages outside java.base the framework can reach.
OWNERS = {"java.awt": "java.desktop", "javax.imageio": "java.desktop", "javax.swing": "java.desktop",
          "java.beans": "java.desktop", "javax.sound": "java.desktop", "java.util.logging": "java.logging",
          "javax.xml": "java.xml", "org.w3c.dom": "java.xml", "org.xml.sax": "java.xml", "java.sql": "java.sql",
          "java.net.http": "java.net.http", "sun.misc": "jdk.unsupported",
          "java.lang.management": "java.management", "javax.management": "java.management",
          "com.sun.management": "jdk.management"}


def modules():
    text = (ROOT / "tools/dex/make_jre.py").read_text(encoding="utf-8")
    return set(re.search(r'^MODULES = "([^"]+)"', text, re.M).group(1).split(","))


class JreModulesTest(unittest.TestCase):
    def test_framework_jdk_packages_are_in_the_jre(self):
        shipped, missing = modules(), {}
        for source in FRAMEWORK.rglob("*.java"):
            text = source.read_text(encoding="utf-8", errors="replace")
            for prefix, module in OWNERS.items():
                if re.search(r"\b" + re.escape(prefix) + r"\.", text) and module not in shipped:
                    missing.setdefault(module, []).append(str(source.relative_to(ROOT)))
        self.assertEqual(missing, {}, "make_jre.py MODULES lacks modules the framework uses")

    def test_android_api_jdk_modules_are_in_the_jre(self):
        # Games call Android's java.* and javax.* API directly, not only through the framework:
        # java.sql and javax.sql are Android API (Gson loads java.sql.Time), as are logging and XML.
        self.assertLessEqual({"java.logging", "java.xml", "java.sql"}, modules())

    def test_smb_rpc_exceptions_are_in_the_jre(self):
        # 4XVR loads java.rmi.UnmarshalException when opening an SMB share (issue 197).
        self.assertIn("java.rmi", modules())

    def test_tls_and_ec_crypto_are_in_the_jre(self):
        # JDK 21 keeps SunEC in jdk.crypto.ec (java.base from JDK 22). Without it JSSE offers no
        # ECDHE group or suite and Google/Firebase servers answer handshake_failure (issue 168);
        # Android's EC KeyPairGenerator, KeyAgreement and Signature algorithms need it as well.
        self.assertIn("jdk.crypto.ec", modules())


    def test_optional_webkit_modules(self):
        self.assertFalse({"java.net.http", "jdk.jsobject", "jdk.xml.dom"} - modules())

    def test_android_charsets_are_in_the_jre(self):
        # Android encodes and decodes GB2312, GBK, Big5, Shift_JIS, EUC-KR and the other extended
        # charsets; java.base has only the standard ones and jdk.charsets the rest. Skybox VR's
        # String.getBytes("GB2312") threw UnsupportedEncodingException in release builds (issue 198).
        self.assertIn("jdk.charsets", modules())

if __name__ == "__main__":
    sys.exit(unittest.main())
