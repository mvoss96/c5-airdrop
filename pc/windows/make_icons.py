"""Build the derived icons: the dimmed tray icons and the dev build's marked icons.

Usage: python make_icons.py   (writes the icons next to this file)

The drawn icons are app.ico (the program), tray-dark.ico (dark, for a light taskbar) and
tray-light.ico (white, for a dark taskbar), each with its SVG source. From them:
- tray-dark-off.ico and tray-light-off.ico, dimmed, shown while no stick is found or
  visibility is paused;
- a "-dev" copy of each icon with an orange dot at the bottom right, used by dev builds.
"""
from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
OPACITY = 0.4                                   # of the dimmed icon
DOT = (255, 140, 0, 255)                        # the dev mark
DOT_SIZE = 0.38                                 # its diameter, of the icon's width
GAP = 0.06                                      # transparent ring around it, of the width
SCALE = 8                                       # supersampling for a smooth edge


def frames(source: str) -> list[Image.Image]:
    """Every size of an icon file, smallest first."""
    ico = Image.open(HERE / source)
    return [ico.ico.getimage(size).convert("RGBA") for size in sorted(ico.ico.sizes())]


def save(images: list[Image.Image], target: str) -> None:
    images[-1].save(HERE / target, sizes=[i.size for i in images], append_images=images[:-1])


def dim(img: Image.Image) -> Image.Image:
    img = img.copy()
    img.putalpha(img.getchannel("A").point(lambda a: round(a * OPACITY)))
    return img


def mark(img: Image.Image) -> Image.Image:
    """The icon with the dev dot in its bottom right corner."""
    w = img.width
    big = w * SCALE
    d = DOT_SIZE * big
    g = GAP * big
    cut = Image.new("L", (big, big), 0)
    ImageDraw.Draw(cut).ellipse((big - d - 2 * g, big - d - 2 * g, big, big), fill=255)
    dot = Image.new("L", (big, big), 0)
    ImageDraw.Draw(dot).ellipse((big - d - g, big - d - g, big - g, big - g), fill=255)
    cut = cut.resize((w, w), Image.LANCZOS)
    dot = dot.resize((w, w), Image.LANCZOS)
    out = img.copy()
    alpha = Image.composite(Image.new("L", (w, w), 0), out.getchannel("A"), cut)
    out.putalpha(alpha)
    return Image.composite(Image.new("RGBA", (w, w), DOT), out, dot)


if __name__ == "__main__":
    for name in ("tray-dark", "tray-light"):
        save([dim(i) for i in frames(f"{name}.ico")], f"{name}-off.ico")
    for name in ("app", "tray-dark", "tray-light", "tray-dark-off", "tray-light-off"):
        save([mark(i) for i in frames(f"{name}.ico")], f"{name}-dev.ico")
