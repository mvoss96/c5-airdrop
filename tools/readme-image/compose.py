"""Compose docs/images/overview.png from the screenshots capture.ps1 takes.

The send window and the settings side by side on a dark blue gradient, the accept
notification over their bottom right, with rounded corners and soft shadows as in
Windows 11.

Usage: python compose.py DIR OUT --toast LEFT,TOP,RIGHT,BOTTOM
DIR holds readme.png, settings.png and screen.png; --toast is the notification's box in
screen.png, in pixels (open screen.png to read it off).
"""
import argparse

from PIL import Image, ImageDraw, ImageFilter


def rounded(im, r):
    """Give im rounded corners and the faint light border Windows draws around dark windows."""
    mask = Image.new('L', im.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, im.width - 1, im.height - 1], r, fill=255)
    im = im.convert('RGBA')
    im.putalpha(mask)
    ImageDraw.Draw(im).rounded_rectangle([0, 0, im.width - 1, im.height - 1], r,
                                         outline=(255, 255, 255, 38), width=1)
    return im


def with_shadow(canvas, im, pos, blur=28, dy=14, alpha=150):
    """Put im onto canvas at pos over a soft shadow."""
    s = Image.new('RGBA', canvas.size, (0, 0, 0, 0))
    s.paste((0, 0, 0, 255), (pos[0], pos[1] + dy), im.split()[3].point(lambda v: alpha if v else 0))
    canvas.alpha_composite(s.filter(ImageFilter.GaussianBlur(blur)))
    canvas.alpha_composite(im, pos)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('dir')
    ap.add_argument('out')
    ap.add_argument('--toast', required=True)
    a = ap.parse_args()
    box = tuple(int(v) for v in a.toast.split(','))

    send = rounded(Image.open(f'{a.dir}/readme.png'), 8)
    settings = rounded(Image.open(f'{a.dir}/settings.png'), 8)
    toast = rounded(Image.open(f'{a.dir}/screen.png').convert('RGB').crop(box), 8)

    pad, gap, step = 64, 48, 40               # margins, space between, settings lower by step
    w = pad * 2 + send.width + gap + settings.width
    h = pad * 2 + send.height + step
    canvas = Image.new('RGBA', (w, h))
    top, bottom = (38, 58, 96), (14, 20, 36)
    draw = ImageDraw.Draw(canvas)
    for y in range(h):
        t = y / (h - 1)
        draw.line([(0, y), (w, y)], fill=tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)))
    glow = Image.new('RGBA', (w, h), (0, 0, 0, 0))     # lighter at the top left
    ImageDraw.Draw(glow).ellipse([-w // 4, -h // 2, w // 2, h // 2], fill=(90, 140, 220, 70))
    canvas.alpha_composite(glow.filter(ImageFilter.GaussianBlur(120)))

    with_shadow(canvas, send, (pad, pad))
    with_shadow(canvas, settings, (pad + send.width + gap, pad + step))
    with_shadow(canvas, toast, (w - toast.width - 28, h - toast.height - 28), blur=22, dy=10, alpha=170)

    # rounded corners, so the picture sits well on GitHub's light and dark pages
    mask = Image.new('L', canvas.size, 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w - 1, h - 1], 16, fill=255)
    canvas.putalpha(mask)
    canvas.save(a.out, optimize=True)


if __name__ == '__main__':
    main()
