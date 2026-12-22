#!/usr/bin/env python3
"""
Measure what the panel's six inks really look like, from RAW photos of a test frame.

    python tools/calibrate.py pattern                       # makes build/calibration/ink_test.e6 (and a .png)
    python tools/calibrate.py measure DSC_0001.NEF ...      # prints the ink colours
    python tools/calibrate.py measure DSC_0001.NEF --write  # and puts them in convert.py and plugin.js

Shooting:
  1. Copy ink_test.e6 to /photos on the SD card and show it. Set "Change every" long enough that it stays up.
  2. Lay a neutral reference (grey card, or white PTFE with --ref 0.98) flat on the box in the middle, covering
     the whole cross. It may overlap the coloured patches a little.
  3. One daylight-like light (window or flash, no mixed lamps), from about 45 degrees to the side, no reflections
     in the panel. Camera square on, panel filling most of the picture, all four ring marks visible.
  4. Uncompressed or lossless compressed RAW (not Nikon High Efficiency), lowest ISO, sharp, nothing clipped.
     Two or three frames, with the light moved to the other side for one, show how repeatable it is.

How it works: every ink appears about ten times across the frame, so the unevenness of the light (a smooth
surface) and the ink colours are fitted together. The reference sets white balance and exposure, and the camera's
built-in RAW-to-XYZ matrix does the rest. The table for dithering is scaled so that white keeps the brightness it
has now (--white); so the reference has to be neutral, but its reflectance only matters for the absolute figures.
"""
import argparse
import itertools
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage

from convert import CODES, INKS, PANEL_H, PANEL_W

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "build" / "calibration"
TABLES = [ROOT / "tools" / "convert.py", ROOT / "src" / "plugins" / "photos" / "ui" / "plugin.js"]
NAMES = [n for n, _, _ in INKS]
BLACK, WHITE = NAMES.index("black"), NAMES.index("white")

# ---- test frame layout, in panel pixels (5.92 px/mm)
CELL, X0, Y0 = 130, 80, 150
REF_BOX = (X0 + 2 * CELL, Y0 + 3 * CELL, X0 + 6 * CELL, Y0 + 7 * CELL)  # for the reference: 520 px, 88 mm
MARKS = np.array([(75, 75), (PANEL_W - 75, 75), (PANEL_W - 75, PANEL_H - 75), (75, PANEL_H - 75)], float)
RINGS = ((55, BLACK), (38, WHITE), (22, BLACK))
# Every ink spread evenly over the frame, but irregular: turned upside down, no ink lands on another one consistently,
# which is how the photo's orientation is recognised. Photos only match the layout they were taken of.
LAYOUT = ("WRKGBGBY", "YBGYGWRG", "WKWBYRYW", "KB....RY", "GW....YK",
          "KR....GW", "YK....RB", "RBGYWKWR", "KWKRBYRG", "RBWKGBKY")
# (centre x, centre y, ink)
PATCHES = [(X0 + (c + .5) * CELL, Y0 + (r + .5) * CELL, "KWYRBG".index(k))
           for r, row in enumerate(LAYOUT) for c, k in enumerate(row) if k != "."]

XYZ_FROM_SRGB = np.array([[0.4124564, 0.3575761, 0.1804375],
                          [0.2126729, 0.7151522, 0.0721750],
                          [0.0193339, 0.1191920, 0.9503041]])


class Problem(Exception):
    pass


def to_srgb(lin):
    lin = np.clip(lin, 0, 1)
    return np.where(lin <= 0.0031308, 12.92 * lin, 1.055 * lin ** (1 / 2.4) - 0.055) * 255


def to_linear(v):
    v = np.asarray(v, float) / 255
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


# ---------------------------------------------------------------- test frame
def pattern() -> np.ndarray:
    """The test frame as ink indexes, 1600 x 1200."""
    im = Image.new("L", (PANEL_W, PANEL_H), WHITE)
    d = ImageDraw.Draw(im)
    d.fontmode = "1"
    for x, y in MARKS:
        for r, ink in RINGS:
            d.ellipse((x - r, y - r, x + r, y + r), fill=ink)
    for x, y, ink in PATCHES:
        h = CELL / 2 - 4
        d.rectangle((x - h, y - h, x + h - 1, y + h - 1), fill=ink)
    x0, y0, x1, y1 = REF_BOX
    d.rectangle((x0 + 6, y0 + 6, x1 - 7, y1 - 7), outline=BLACK, width=4)
    d.line((x0 + 40, y0 + 90, x1 - 40, y1 - 40), fill=BLACK, width=8)
    d.line((x1 - 40, y0 + 90, x0 + 40, y1 - 40), fill=BLACK, width=8)
    d.text(((x0 + x1) / 2, y0 + 48), "Grey card here", fill=BLACK, anchor="mm", font=ImageFont.load_default(48))
    return np.asarray(im)


def cmd_pattern(args) -> None:
    idx = pattern()
    codes = CODES[idx]
    args.out.mkdir(parents=True, exist_ok=True)
    f = args.out / "ink_test.e6"
    f.write_bytes(((codes[:, 0::2] << 4) | codes[:, 1::2]).tobytes())
    lut = np.array([rgb for _, _, rgb in INKS], np.uint8)
    Image.fromarray(lut[idx]).save(f.with_suffix(".png"))
    print(f"{f}\n{f.with_suffix('.png')}\nCopy the .e6 to /photos on the SD card.")


# ---------------------------------------------------------------- RAW
def read_raw(path: Path):
    """Linear camera RGB at half size (one pixel per 2x2 Bayer block, no demosaicing), clipped mask, and the
    matrix from white-balanced camera RGB to linear sRGB."""
    import rawpy
    try:
        raw = rawpy.imread(str(path))
    except rawpy.LibRawError as e:
        raise Problem(f"can't open it as a RAW file ({e})")
    with raw:
        if raw.raw_pattern is None or raw.raw_pattern.shape != (2, 2):
            raise Problem("only cameras with a normal Bayer sensor are supported")
        cam_from_xyz = np.array(raw.rgb_xyz_matrix, float)[:3]
        if cam_from_xyz.any():
            m = cam_from_xyz @ XYZ_FROM_SRGB
            matrix = np.linalg.inv(m / m.sum(1, keepdims=True))
        else:  # DNG: only here, already inverted
            matrix = np.array(raw.color_matrix, float)[:3, :3]
            if not matrix.any() or np.allclose(matrix, np.eye(3)):
                raise Problem("the RAW library has no colour matrix for this camera; convert the file to DNG first")
        try:
            data = raw.raw_image_visible.astype(np.float32)
        except rawpy.LibRawError as e:
            raise Problem(f"can't decode it ({e}); use uncompressed or lossless compressed RAW")
        h, w = data.shape[0] // 2 * 2, data.shape[1] // 2 * 2
        colors = raw.raw_colors_visible[:2, :2]
        desc = raw.color_desc.decode()
        black, white = raw.black_level_per_channel, float(raw.white_level)
        rgb = np.zeros((h // 2, w // 2, 3), np.float32)
        count = np.zeros(3)
        clipped = np.zeros(rgb.shape[:2], bool)
        for r, c in itertools.product(range(2), range(2)):
            plane = data[r:h:2, c:w:2]
            ch = "RGB".index(desc[colors[r, c]])
            clipped |= plane >= 0.97 * white
            rgb[..., ch] += (plane - black[colors[r, c]]) / (white - black[colors[r, c]])
            count[ch] += 1
    return rgb / count, clipped, matrix


# ---------------------------------------------------------------- finding the frame
def find_marks(rgb: np.ndarray) -> list:
    """Centres (x, y) of everything that looks like a ring mark: a dark dot centred in a dark ring."""
    k = max(1, round(max(rgb.shape[:2]) / 2000))
    h, w = rgb.shape[0] // k * k, rgb.shape[1] // k * k
    g = np.sqrt(np.clip(rgb[:h, :w, 1], 0, None).reshape(h // k, k, w // k, k).mean((1, 3)))
    dark = g < 0.8 * ndimage.uniform_filter(g, max(g.shape) // 12)
    lab, n = ndimage.label(dark)
    if not n:
        return []
    area = np.bincount(lab.ravel(), minlength=n + 1)
    boxes = ndimage.find_objects(lab)
    blobs = []
    for i, (sy, sx) in enumerate(boxes, 1):
        bh, bw = sy.stop - sy.start, sx.stop - sx.start
        if area[i] >= 20 and 0.5 < bw / bh < 2 and max(bh, bw) < max(g.shape) / 6:
            blobs.append((i, (sx.start + sx.stop) / 2, (sy.start + sy.stop) / 2, bw, bh, area[i] / (bw * bh)))
    dots = [b for b in blobs if b[5] > 0.65]
    rings = [b for b in blobs if 0.25 < b[5] < 0.6]  # a perfect one: 0.41
    found = []
    for i, x, y, bw, bh, _ in dots:
        for _, rx, ry, rw, rh, _ in rings:
            if abs(x - rx) < 0.1 * rw and abs(y - ry) < 0.1 * rh and 1.8 < rw / bw < 3.6 and 1.8 < rh / bh < 3.6:
                cy, cx = ndimage.center_of_mass(lab[boxes[i - 1]] == i)
                found.append(((cx + boxes[i - 1][1].start + .5) * k - .5, (cy + boxes[i - 1][0].start + .5) * k - .5))
                break
    return found


def homography(src: np.ndarray, dst: np.ndarray) -> np.ndarray:
    rows = []
    for (x, y), (u, v) in zip(src, dst):
        rows += [[x, y, 1, 0, 0, 0, -u * x, -u * y], [0, 0, 0, x, y, 1, -v * x, -v * y]]
    return np.append(np.linalg.solve(np.array(rows), dst.ravel()), 1).reshape(3, 3)


def sample(planes: np.ndarray, H: np.ndarray, x: float, y: float, half: float) -> np.ndarray:
    """Pixels (n, channels) of the photo inside a square of the frame."""
    t = np.linspace(-half, half, 21)
    gx, gy = np.meshgrid(x + t, y + t)
    u, v, s = H @ np.stack([gx.ravel(), gy.ravel(), np.ones(gx.size)])
    return np.stack([ndimage.map_coordinates(planes[..., c], (v / s, u / s), order=1, mode="nearest")
                     for c in range(planes.shape[2])], 1)


# ---------------------------------------------------------------- fit
def surface(x, y):
    x, y = np.asarray(x) / PANEL_W - .5, np.asarray(y) / PANEL_H - .5
    return np.stack([x, y, x * x, x * y, y * y], -1)


def fit(values: np.ndarray):
    """log(value) = ink + smooth light surface, per channel; patches that don't fit (covered, reflection) drop out.
    Returns ink values at the frame's centre (6, 3), surface coefficients (5, 3), rms error, patches kept."""
    p = np.array(PATCHES)
    ink = p[:, 2].astype(int)
    A = np.hstack([np.eye(6)[ink], surface(p[:, 0], p[:, 1])])
    Y = np.log(np.clip(values, 1e-5, None))
    w = np.ones(len(p))
    for _ in range(30):
        coef = np.linalg.lstsq(A * w[:, None], Y * w[:, None], rcond=None)[0]
        err = np.abs(Y - A @ coef).max(1)
        lim = max(4 * np.median(err), 0.02)
        w = np.where(err < lim, 1 - (err / lim) ** 2, 0)
    keep = w > 0
    rms = float(np.sqrt(np.mean((Y - A @ coef)[keep] ** 2)))
    green = coef[:6, 1]
    if min(np.bincount(ink[keep], minlength=6)) < 3 or green.argmax() != WHITE or green.argmin() != BLACK:
        rms = np.inf
    return np.exp(coef[:6]), coef[6:], rms, keep


def overview(path: Path, rgb: np.ndarray, marks, H=None, keep=None) -> Path:
    im = rgb / max(np.percentile(rgb, 99.5), 1e-6)
    im = Image.fromarray(to_srgb(im / np.maximum(im.reshape(-1, 3).mean(0), 1e-6) * im.mean()).astype(np.uint8))
    d = ImageDraw.Draw(im)
    s = max(im.size) / 200
    for x, y in marks:
        d.ellipse((x - s, y - s, x + s, y + s), outline=(255, 0, 255), width=3)

    def outline(x, y, half, colour):
        q = H @ np.array([[x - half, x + half, x + half, x - half], [y - half, y - half, y + half, y + half], [1] * 4])
        d.polygon([tuple(c) for c in (q[:2] / q[2]).T], outline=colour, width=2)

    if H is not None:
        for (x, y, _), k in zip(PATCHES, keep):
            outline(x, y, CELL * .3, (255, 255, 255) if k else (255, 0, 255))
        outline((REF_BOX[0] + REF_BOX[2]) / 2, (REF_BOX[1] + REF_BOX[3]) / 2, CELL * .8, (255, 255, 255))
    OUT.mkdir(parents=True, exist_ok=True)
    f = OUT / f"{path.stem}_check.png"
    im.save(f)
    return f


def measure(path: Path, ref: float, corners=None) -> np.ndarray:
    """The six inks as linear sRGB, absolute (1 = perfect white)."""
    rgb, clipped, matrix = read_raw(path)
    marks = corners or find_marks(rgb)
    if not 4 <= len(marks) <= 10:
        f = overview(path, rgb, marks)
        raise Problem(f"found {len(marks)} of the 4 ring marks. Reshoot with all of them visible and sharp, or read "
                      f"their centres off {f} and pass --corners x,y x,y x,y x,y")

    # Which marks, and which way up: only the right choice makes the patches fit.
    best = None
    for four in itertools.combinations(marks, 4):
        q = np.array(four)
        a = q - q.mean(0)
        q = q[np.argsort(np.arctan2(a[:, 1], a[:, 0]))]  # clockwise in the picture, like MARKS
        for turn in range(4):
            try:
                H = homography(MARKS, np.roll(q, turn, 0))
            except np.linalg.LinAlgError:
                continue
            v = np.array([np.median(sample(rgb, H, x, y, CELL * .3), 0) for x, y, _ in PATCHES])
            inks, light, rms, keep = fit(v)
            if best is None or rms < best[3]:
                best = (H, inks, light, rms, keep)
    if best is None or best[3] > 0.15:
        raise Problem("the patches don't look like the test frame. See " + str(overview(path, rgb, marks)))
    H, inks, light, rms, keep = best
    check = overview(path, rgb, marks, H, keep)
    print(f"{path.name}: {keep.sum()} of {len(keep)} patches used, fit error {rms * 100:.1f} %, check {check}")
    if rms > 0.04:
        print("  WARNING: uneven fit; look for reflections or shadows on the panel")

    planes = np.dstack([rgb, clipped])
    if max(sample(planes, H, x, y, CELL * .3)[:, 3].mean() for (x, y, _), k in zip(PATCHES, keep) if k) > 0.01:
        raise Problem("the panel is overexposed in the RAW data; expose less")
    cx, cy = (REF_BOX[0] + REF_BOX[2]) / 2, (REF_BOX[1] + REF_BOX[3]) / 2
    r = sample(planes, H, cx, cy, CELL * .8)
    if r[:, 3].mean() > 0.01:
        raise Problem("the reference is overexposed in the RAW data; expose less")
    card = np.median(r[:, :3], 0)
    if np.mean(np.abs(r[:, 1] / card[1] - 1) > 0.25) > 0.01:
        raise Problem("the reference doesn't cover the cross in the middle (or isn't there)")

    camera = inks / (card / np.exp(surface(cx, cy) @ light)) * ref  # white-balanced: neutral = equal channels
    return camera @ matrix.T


# ---------------------------------------------------------------- results
def hexrgb(v) -> str:
    return "#%02X%02X%02X" % tuple(int(c) for c in v)


def write_table(path: Path, table: np.ndarray) -> None:
    with open(path, encoding="utf-8", newline="") as f:
        s = f.read()
    for (name, code, _), rgb in zip(INKS, table):
        new = ", ".join(f"0x{int(c):02X}" for c in rgb)
        s, n = re.subn(rf"(0x{code:X}, \(?)0x[0-9A-F]{{2}}, 0x[0-9A-F]{{2}}, 0x[0-9A-F]{{2}}", rf"\g<1>{new}", s)
        if n != 1:
            raise Problem(f"{path}: found {n} entries for {name}, expected 1; nothing written there")
    with open(path, "w", encoding="utf-8", newline="") as f:
        f.write(s)
    print(f"Updated {path}")


def cmd_measure(args) -> None:
    corners = [tuple(float(v) for v in c.split(",")) for c in args.corners] if args.corners else None
    if corners and len(args.photos) > 1:
        raise Problem("--corners is for one photo at a time")
    runs = []
    for p in args.photos:
        try:
            runs.append(measure(p, args.ref, corners))
        except Problem as e:
            raise Problem(f"{p.name}: {e}")
    runs = np.array(runs)
    lin = runs.mean(0)
    lum = lin @ XYZ_FROM_SRGB[1]
    gain = to_linear(args.white) / lum[WHITE]
    table = np.rint(to_srgb(lin * gain)).astype(int)
    spread = np.ptp(to_srgb(runs * gain), 0).max(1)

    print(f"\n{'ink':8}{'reflects':>9}  {'absolute':9}{'now':9}{'measured':9}" + ("  spread" if len(runs) > 1 else ""))
    for i, (name, _, old) in enumerate(INKS):
        print(f"{name:8}{lum[i] * 100:8.1f}%  {hexrgb(np.rint(to_srgb(lin[i]))):9}{hexrgb(old):9}{hexrgb(table[i]):9}"
              + (f"  {spread[i]:4.0f}" if len(runs) > 1 else ""))
    print(f"\n'measured' is the dithering table: scaled so white is as bright as {args.white}.")
    if len(runs) > 1 and spread.max() > 8:
        print("WARNING: the photos disagree (spread is in 0-255 steps); check for reflections before using this.")
    if (lin * gain).min() < -0.005:
        print("Some inks are outside sRGB; those channels are clipped to 0.")
    if args.write:
        for t in TABLES:
            write_table(t, table)
        print("Now run: python tools/build_ui.py, look at a photo in the page, and flash.")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pattern", help="make the test frame")
    p.add_argument("out", type=Path, nargs="?", default=OUT, help="folder (default build/calibration)")
    p.set_defaults(run=cmd_pattern)
    m = sub.add_parser("measure", help="measure the inks from RAW photos of it")
    m.add_argument("photos", type=Path, nargs="+")
    m.add_argument("--ref", type=float, default=0.18, help="reflectance of the reference (default 0.18, a grey card)")
    m.add_argument("--white", type=int, default=0xE8, help="level white gets in the dithering table (default 232)")
    m.add_argument("--corners", nargs=4, metavar="x,y", help="ring mark centres in the check picture, any order")
    m.add_argument("--write", action="store_true", help="put the result in convert.py and plugin.js")
    m.set_defaults(run=cmd_measure)
    args = ap.parse_args()
    try:
        args.run(args)
    except Problem as e:
        print(f"Error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
