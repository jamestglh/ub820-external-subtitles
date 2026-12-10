#!/usr/bin/env python3
"""Makes generated/ui/room_png.h: the Subtitle Configurator's own images.

- look<i>_N / look<i>_X: each look's thumbnail (normal; dimmed while the engine that draws
  styles is not running), "See you." drawn by libubsubtext itself (tools/ui/room_thumbs.c,
  host build, FreeType 2.13.3 with the player's ROM fonts) on a dusk plate, the same crop
  as the approved mockups (ui-opus v2): 400x300 of the 1080-line screen around the
  subtitle, shown at 200x150 (100x75 logical);
- yours_D: the Your style tile before there is one (a plus);
- sw_<i> (value boxes) and pal_<i> (the colour list): the palette of room.c.
Focus is not an image: the room puts the native focus yellow behind a tile or swatch.
The player's fonts are not part of this repository, so the header is committed and this
script is only run when a look, a colour or the plate changes (Windows Python with Pillow,
the build in WSL as the tests):

    python tools/ui/make_room_assets.py <firmware>/romfs/local/fonts
"""
import os
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

SRC = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(SRC / "lib" / "subtext"))
import subtext_build as SB  # noqa: E402

ROOM = SRC / "features/subtitles/ui/room.c"
OUT = SRC / "generated/ui/room_png.h"
W, H = 1920, 1080


def linux(p):
    s = str(Path(p).resolve()).replace("\\", "/")
    return "/mnt/" + s[0].lower() + s[2:] if os.name == "nt" else s


def wsl(cmd):
    r = subprocess.run([*(["wsl.exe", "-d", "Ubuntu", "--"] if os.name == "nt" else []), "bash", "-lc", cmd], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stdout + r.stderr)
    return r.stdout


def render(fonts, out):
    root = linux(SRC)
    srcs = " ".join(shlex.quote(root + "/" + s) for s in SB.ALL_SOURCES + SB.FT_SOURCES)
    exe = linux(out) + "/room_thumbs"
    wsl(f"gcc -std=gnu11 -O2 -w -I{shlex.quote(root)} {SB.ft_flags(root)} {shlex.quote(root + '/tools/ui/room_thumbs.c')} {srcs} -lm -o {exe}")
    print(wsl(f"{exe} {shlex.quote(linux(fonts))} {shlex.quote(linux(out))}").strip())


def plate():
    """A dusk landscape: sky from amber to deep brown, two dune lines (like the film plate
    of the mockups, drawn here so the repository holds no photograph)."""
    im = Image.new("RGB", (W, H))
    d = ImageDraw.Draw(im)
    for y in range(H):
        t = y / H
        d.line([(0, y), (W, y)], fill=(int(214 - 120 * t), int(118 - 80 * t), int(62 - 40 * t)))
    for base, colour in ((640, (150, 72, 38)), (820, (110, 50, 28)), (960, (78, 34, 20))):
        pts = [(x, base + int(40 * __import__("math").sin(x / 260.0 + base))) for x in range(0, W + 40, 40)]
        d.polygon(pts + [(W, H), (0, H)], fill=colour)
    return im.filter(ImageFilter.GaussianBlur(2))


def framed(im, colour, width):
    im = im.copy()
    d = ImageDraw.Draw(im)
    for i in range(width):
        d.rectangle([i, i, im.width - 1 - i, im.height - 1 - i], outline=colour)
    return im


def thumb(bg, sub):
    a = sub.getchannel("A")
    box = a.getbbox()
    cy = (box[1] + box[3]) // 2 - 20 if box else 880
    im = bg.convert("RGBA")
    im.alpha_composite(sub)
    return im.crop((960 - 200, cy - 150, 960 + 200, cy + 150)).resize((200, 150), Image.LANCZOS).convert("RGB")


def palette():
    text = ROOM.read_text(encoding="utf-8")
    block = text[text.index("ro_colours[12]={"):text.index("};", text.index("ro_colours[12]={"))]
    return [int(m.group(1), 16) for m in re.finditer(r"\{0x([0-9A-Fa-f]{6}),\"", block)]


def png_bytes(im):
    import io
    b = io.BytesIO()
    im.save(b, "PNG", optimize=True)
    return b.getvalue()


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    fonts = Path(sys.argv[1])
    images = []
    with tempfile.TemporaryDirectory() as tmp:
        render(fonts, Path(tmp))
        bg = plate()
        n = 0
        while (Path(tmp) / f"look{n}.argb").exists():
            raw = (Path(tmp) / f"look{n}.argb").read_bytes()
            sub = Image.frombuffer("RGBA", (W, H), raw, "raw", "BGRA", 0, 1)
            t = thumb(bg, sub)
            images.append((f"look{n}_N", framed(t, (70, 70, 70), 2)))
            images.append((f"look{n}_X", framed(Image.blend(t, Image.new("RGB", t.size, (0, 0, 0)), 0.65), (60, 60, 60), 2)))
            n += 1
    t = Image.new("RGB", (200, 150), (34, 34, 34))
    d = ImageDraw.Draw(t)
    d.rounded_rectangle([8, 8, 191, 141], 10, outline=(110, 110, 110), width=3)
    d.line([(100, 52), (100, 98)], fill=(150, 150, 150), width=6)
    d.line([(77, 75), (123, 75)], fill=(150, 150, 150), width=6)
    images.append(("yours_D", t))
    for i, rgb in enumerate(palette()):
        c = (rgb >> 16, rgb >> 8 & 255, rgb & 255)
        images.append((f"sw_{i}", framed(Image.new("RGB", (72, 36), c), (128, 128, 128), 2)))
        images.append((f"pal_{i}", framed(framed(Image.new("RGB", (112, 84), c), (20, 20, 20), 6), (90, 90, 90), 2)))
    out = ["/* Made by tools/ui/make_room_assets.py (look thumbnails drawn by libubsubtext with the",
           " * player's ROM fonts); see there. */", "#ifndef UB_ROOM_PNG_H", "#define UB_ROOM_PNG_H", "#include <stddef.h>"]
    for name, im in images:
        data = png_bytes(im)
        out.append(f"static const unsigned char ub_room_{name}_png[]={{")
        for k in range(0, len(data), 16):
            out.append(",".join(f"0x{b:02x}" for b in data[k:k + 16]) + ",")
        out.append("};")
    out.append("static const struct { const char *name; const unsigned char *png; size_t size; } ub_room_png[]={")
    for name, _ in images:
        out.append(f' {{"{name}",ub_room_{name}_png,sizeof ub_room_{name}_png}},')
    out += ["};", "#endif", ""]
    OUT.write_text("\n".join(out), encoding="ascii", newline="\n")
    print(f"{len(images)} images, {sum(len(png_bytes(im)) for _, im in images)} bytes -> {OUT}")


if __name__ == "__main__":
    main()
