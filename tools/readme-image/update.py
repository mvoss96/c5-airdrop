"""Renew docs/images/overview.png, the README's picture of the Windows program.

Builds sendcheck and toastcheck, shows the send window, the settings and the accept
notification with sample data in English, takes screenshots of them and puts them
together: the two windows side by side on a dark blue gradient, the notification over
their bottom right, with rounded corners and soft shadows as in Windows 11.

Usage, on Windows from the repository with Pillow installed and pc/build configured:
    python tools/readme-image/update.py
Turn off "Do not disturb" first, or Windows keeps the notification off the screen.
"""
import ctypes
import os
import shutil
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageGrab

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / 'pc' / 'build'
OUT = ROOT / 'docs' / 'images' / 'overview.png'

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
dwmapi = ctypes.windll.dwmapi


# ---- building -----------------------------------------------------------------------------

def build():
    """Build sendcheck and toastcheck in pc/build, in the Visual Studio build environment."""
    vswhere = Path(r'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe')
    vs = subprocess.run([vswhere, '-latest', '-products', '*', '-property', 'installationPath'],
                        capture_output=True, text=True, check=True).stdout.strip()
    vcvars = Path(vs) / 'VC' / 'Auxiliary' / 'Build' / 'vcvars64.bat'
    subprocess.run(f'"{vcvars}" >nul 2>nul && cmake --build "{BUILD}" --target sendcheck toastcheck',
                   shell=True, check=True)


# ---- screenshots --------------------------------------------------------------------------

def window_of(pid, timeout=10):
    """The visible top-level window of process pid, once it has one."""
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    end = time.time() + timeout
    while time.time() < end:
        found.clear()
        user32.EnumWindows(each, 0)
        if found:
            return found[0]
        time.sleep(0.2)
    sys.exit(f'process {pid} showed no window')


def window_image(hwnd):
    """The window as Windows draws it, without its invisible resize border."""
    rect, frame = wintypes.RECT(), wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rect))
    dwmapi.DwmGetWindowAttribute(hwnd, 9, ctypes.byref(frame), ctypes.sizeof(frame))  # extended frame bounds
    w, h = rect.right - rect.left, rect.bottom - rect.top
    screen = user32.GetDC(0)
    dc = gdi32.CreateCompatibleDC(screen)
    bmp = gdi32.CreateCompatibleBitmap(screen, w, h)
    gdi32.SelectObject(dc, bmp)
    user32.PrintWindow(hwnd, dc, 2)             # PW_RENDERFULLCONTENT

    class BITMAPINFOHEADER(ctypes.Structure):
        _fields_ = [('biSize', wintypes.DWORD), ('biWidth', wintypes.LONG), ('biHeight', wintypes.LONG),
                    ('biPlanes', wintypes.WORD), ('biBitCount', wintypes.WORD),
                    ('biCompression', wintypes.DWORD), ('biSizeImage', wintypes.DWORD),
                    ('biXPelsPerMeter', wintypes.LONG), ('biYPelsPerMeter', wintypes.LONG),
                    ('biClrUsed', wintypes.DWORD), ('biClrImportant', wintypes.DWORD)]

    info = BITMAPINFOHEADER(ctypes.sizeof(BITMAPINFOHEADER), w, -h, 1, 32)  # top-down rows
    data = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(dc, bmp, 0, h, data, ctypes.byref(info), 0)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(dc)
    user32.ReleaseDC(0, screen)
    im = Image.frombuffer('RGB', (w, h), data, 'raw', 'BGRX', 0, 1)
    return im.crop((frame.left - rect.left, frame.top - rect.top,
                    frame.right - rect.left, frame.bottom - rect.top))


def send_windows(work):
    """Screenshots of sendcheck's send window and settings page."""
    # sendcheck lists the files of its own folder: two sample photos next to it
    for f in ('sendcheck.exe', 'libssl-3-x64.dll', 'libcrypto-3-x64.dll', 'z.dll'):
        shutil.copy(BUILD / f, work)
    (work / 'IMG_0412.HEIC').write_bytes(bytes(2457600))
    (work / 'IMG_0413.MOV').write_bytes(bytes(48234496))
    shots = []
    for state in ('readme', 'settings'):
        p = subprocess.Popen([work / 'sendcheck.exe', state], env=english())
        try:
            hwnd = window_of(p.pid)
            time.sleep(2)                       # the devices appear one after another
            shots.append(window_image(hwnd))
        finally:
            p.kill()
            p.wait()                            # so the folder can be deleted
    return shots


def notification():
    """The accept notification, cut out of the screen by comparing it before and after."""
    w, h = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
    scale = user32.GetDpiForSystem() / 96
    # Windows shows a notification 364 px wide at the bottom right, above the taskbar
    box = (w - int(480 * scale), h - int(360 * scale), w, h)
    least = (int(300 * scale), int(120 * scale))       # smaller than that it is something else
    toastcheck = [BUILD / 'toastcheck.exe', 'readme']   # shows it for 6 s, then removes it
    flags = dict(env=english(), stdout=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
    # once without a picture: it also removes one an earlier, interrupted run left behind
    subprocess.run(toastcheck, **flags)
    before = ImageGrab.grab(box)
    p = subprocess.Popen(toastcheck, **flags)
    try:
        # until it is there and has stopped sliding: the same place twice in a row
        last = None
        for _ in range(10):
            time.sleep(0.5)
            after = ImageGrab.grab(box)
            found = changed_block(before, after)
            if found and (found[2] - found[0] < least[0] or found[3] - found[1] < least[1]):
                found = None
            if found and found == last:
                return after.crop(found)
            last = found
    finally:
        p.wait()
    sys.exit('no notification appeared: is "Do not disturb" on?')


def changed_block(before, after):
    """The block of rows and columns where many pixels changed, or None. That is the
    notification without its soft shadow, and without a clock that ticked meanwhile."""
    diff = ImageChops.difference(before, after).convert('L').point(lambda v: 255 if v > 12 else 0)
    # the share of changed pixels per row and per column, by shrinking to one column or row
    per_row = list(diff.resize((1, diff.height), Image.BOX).getdata())
    per_col = list(diff.resize((diff.width, 1), Image.BOX).getdata())
    rows = [y for y, v in enumerate(per_row) if v * diff.width / 255 > diff.width * 0.3]
    cols = [x for x, v in enumerate(per_col) if v * diff.height / 255 > diff.height * 0.15]
    return (cols[0], rows[0], cols[-1] + 1, rows[-1] + 1) if rows and cols else None


def english():
    """The environment for a sample program, which then speaks English."""
    return dict(os.environ, C5AIRDROP_LANG='en')


# ---- the picture --------------------------------------------------------------------------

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


def compose(send, settings, toast):
    send, settings, toast = rounded(send, 8), rounded(settings, 8), rounded(toast, 8)
    pad, gap, step = 64, 48, 40               # margins, space between, settings lower by step
    w = pad * 2 + send.width + gap + settings.width
    h = pad * 2 + max(send.height, settings.height + step)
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
    return canvas


def main():
    ctypes.windll.shcore.SetProcessDpiAwareness(2)   # real pixels, also on a scaled screen
    build()
    with tempfile.TemporaryDirectory() as tmp:
        send, settings = send_windows(Path(tmp))
    toast = notification()
    compose(send, settings, toast).save(OUT, optimize=True)
    print(f'wrote {OUT.relative_to(ROOT)} ({send.width}x{send.height} windows, '
          f'{toast.width}x{toast.height} notification)')


if __name__ == '__main__':
    main()
