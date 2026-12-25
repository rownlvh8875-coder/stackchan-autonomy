"""Rebuild the two small Korean screen fonts from the texts in the source.

Needs Node.js with lv_font_conv 1.5.3 and the Pretendard 1.3.9 OTF file:
  npm install lv_font_conv@1.5.3 pretendard@1.3.9
  python make_ui_font.py --converter node_modules/.bin/lv_font_conv --font <Pretendard-SemiBold.otf>
"""

import argparse
import re
import subprocess
from pathlib import Path

MAIN = Path(__file__).resolve().parents[1] / "esp_app/main"
SOURCES = ("k151_face_screen.cpp", "k151_setup_lvgl.cpp")
SIZES = (19, 13)


def screen_characters() -> str:
    """Every non-ASCII character that a string literal can put on the screen."""
    found = set()
    for name in SOURCES:
        for line in (MAIN / name).read_text(encoding="utf-8").splitlines():
            for literal in re.findall(r'"((?:[^"\\]|\\.)*)"', line.split("//")[0]):
                found.update(c for c in literal if ord(c) > 0x7E)
    return "".join(sorted(found))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--converter", type=Path, required=True)
    parser.add_argument("--font", type=Path, required=True)
    args = parser.parse_args()
    for size in SIZES:
        out = MAIN / f"fonts/k151_ui_font_{size}.c"
        command = [str(args.converter), "--font", args.font.name, "-r", "0x20-0x7E"]
        command += ["--symbols", screen_characters(), "--size", str(size), "--bpp", "4"]
        command += ["--no-compress", "--format", "lvgl", "--lv-font-name", out.stem]
        subprocess.run([*command, "-o", str(out)], check=True, cwd=args.font.parent)
        body = out.read_text(encoding="utf-8").replace(f" -o {out}", "")
        body = re.sub(
            r"#ifdef LV_LVGL_H_INCLUDE_SIMPLE.*?#endif",
            "#include <lvgl.h>",
            body,
            count=1,
            flags=re.S,
        )
        notice = "/* Glyph subset of a font under the SIL Open Font License 1.1. See OFL.txt. */\n"
        text = "\n".join(line.rstrip() for line in (notice + body).splitlines()).rstrip("\n")
        out.write_text(text + "\n", encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
