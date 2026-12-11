"""Drops fonts Venture's 2D apps do without from layoutlib's font directory.

NotoSerifCJK (25 MB) only serves CJK text in a serif typeface: each CJK
family's fallbackFor="serif" font. Without it Minikin draws that text with the
family's sans font, which every CJK family keeps.

Usage: trim_fonts.py FONTS_DIR"""
import re
import sys
from pathlib import Path

DROPPED = ("NotoSerifCJK-Regular.ttc",)


def main(fonts: Path):
    for name in DROPPED:
        element = re.compile(r"\s*<font\b[^>]*>\s*" + re.escape(name) + r"\s*(?:<axis\b[^>]*/>\s*)*</font>")
        for xml in sorted(fonts.glob("*.xml")):
            text = xml.read_text(encoding="utf-8")
            trimmed = element.sub("", text)
            if name in trimmed:
                raise SystemExit(f"{xml.name} still names {name}")
            if trimmed != text:
                xml.write_text(trimmed, encoding="utf-8", newline="")
        (fonts / name).unlink(missing_ok=True)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
