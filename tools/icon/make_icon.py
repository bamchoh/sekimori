"""Make the sekimori icon files from tools/icon/icon-source.png (a 1254 px picture of the icon:
a gate, traffic passing through it and a shield with a check, on a rounded square with a
white surround). The white outside the rounded square becomes transparent.
Writes src/app/sekimori.ico (16-256 px) and docs/images/icon.png. Needs Pillow.

    python3 tools/icon/make_icon.py
"""
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "tools" / "icon" / "icon-source.png"
# The rounded square in the source picture (measured): its box and corner radius, in pixels.
BOX = (9, 8, 1246, 1246)
RADIUS = 296
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]


def master() -> Image.Image:
    """The source cut to the rounded square, with a transparent outside, square and cropped."""
    src = Image.open(SOURCE).convert("RGBA")
    scale = 4  # draw the mask larger and scale it down, for a smooth edge
    mask = Image.new("L", (src.width * scale, src.height * scale), 0)
    ImageDraw.Draw(mask).rounded_rectangle([v * scale for v in BOX], radius=RADIUS * scale, fill=255)
    mask = mask.resize(src.size, Image.LANCZOS)
    src.putalpha(mask)
    return src.crop(BOX)


def sized(img: Image.Image, n: int) -> Image.Image:
    out = img.resize((n, n), Image.LANCZOS)
    if n <= 48:  # small sizes get a little sharper, or the gate and the arrow blur together
        out = out.filter(ImageFilter.UnsharpMask(radius=1, percent=60, threshold=2))
    return out


def main() -> None:
    img = master()
    images = [sized(img, n) for n in SIZES]
    ico = ROOT / "src" / "app" / "sekimori.ico"
    images[-1].save(ico, format="ICO", sizes=[(n, n) for n in SIZES], append_images=images[:-1])
    png = ROOT / "docs" / "images" / "icon.png"
    png.parent.mkdir(parents=True, exist_ok=True)
    images[-1].save(png)
    print(f"wrote {ico.relative_to(ROOT)} and {png.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
