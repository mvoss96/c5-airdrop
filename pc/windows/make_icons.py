"""Build the dimmed tray icons shown while no stick is found or visibility is paused.

Usage: python make_icons.py   (writes tray-dark-off.ico and tray-light-off.ico next to this file)

The other icons are drawn ones: app.ico (the program), tray-dark.ico (dark, for a light
taskbar) and tray-light.ico (white, for a dark taskbar), each with its SVG source.
"""
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent
OPACITY = 0.4                                   # of the dimmed icon


def dim(source: str, target: str) -> None:
    """Write target with every size of source at OPACITY."""
    ico = Image.open(HERE / source)
    sizes = sorted(ico.ico.sizes())
    images = []
    for size in sizes:
        img = ico.ico.getimage(size).convert("RGBA")
        img.putalpha(img.getchannel("A").point(lambda a: round(a * OPACITY)))
        images.append(img)
    images[-1].save(HERE / target, sizes=sizes, append_images=images[:-1])


if __name__ == "__main__":
    dim("tray-dark.ico", "tray-dark-off.ico")
    dim("tray-light.ico", "tray-light-off.ico")
