"""Draw the sekimori icon (a checkpoint gate with traffic passing through) and write
src/app/sekimori.ico (16-256 px) and docs/images/icon.png. Needs Pillow.

    python3 tools/icon/make_icon.py
"""
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
BLUE_TOP = (47, 129, 247)
BLUE_BOTTOM = (20, 82, 196)
WHITE = (255, 255, 255, 255)
AMBER = (255, 184, 28, 255)
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]


def draw(size: int) -> Image.Image:
    """The icon at `size` px, drawn at 8x and scaled down. Small sizes use thicker parts."""
    s = size * 8
    u = s / 1024  # design units: 1024 per side
    small = size <= 24

    def box(x0, y0, x1, y1):
        return [round(x0 * u), round(y0 * u), round(x1 * u), round(y1 * u)]

    # Background: rounded square with a vertical gradient.
    grad = Image.new("RGBA", (s, s))
    gd = ImageDraw.Draw(grad)
    for y in range(s):
        t = y / (s - 1)
        c = tuple(round(a + (b - a) * t) for a, b in zip(BLUE_TOP, BLUE_BOTTOM))
        gd.line([(0, y), (s, y)], fill=c + (255,))
    mask = Image.new("L", (s, s), 0)
    margin = 0 if small else 40
    ImageDraw.Draw(mask).rounded_rectangle(
        box(margin, margin, 1024 - margin, 1024 - margin), radius=round(200 * u), fill=255)
    img = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    img.paste(grad, (0, 0), mask)
    d = ImageDraw.Draw(img)

    # The gate: a top beam with raised ends, a tie beam and two posts.
    post = 100 if small else 84
    beam = 110 if small else 86
    d.polygon([(u * 150, u * 230), (u * 874, u * 230), (u * 830, u * 230 + u * beam),
               (u * 194, u * 230 + u * beam)], fill=WHITE)
    d.rectangle(box(250, 400, 774, 400 + (80 if small else 60)), fill=WHITE)
    d.rectangle(box(300, 250, 300 + post, 830), fill=WHITE)
    d.rectangle(box(724 - post, 250, 724, 830), fill=WHITE)

    # Traffic through the gate: an arrow, left to right.
    shaft = 90 if small else 70
    cy = 640
    d.rectangle(box(170, cy - shaft / 2, 700, cy + shaft / 2), fill=AMBER)
    head = 150 if small else 130
    d.polygon([(u * 690, u * (cy - head)), (u * 880, u * cy), (u * 690, u * (cy + head))],
              fill=AMBER)
    return img.resize((size, size), Image.LANCZOS)


def main() -> None:
    images = [draw(n) for n in SIZES]
    ico = ROOT / "src" / "app" / "sekimori.ico"
    images[-1].save(ico, format="ICO", sizes=[(n, n) for n in SIZES], append_images=images[:-1])
    png = ROOT / "docs" / "images" / "icon.png"
    png.parent.mkdir(parents=True, exist_ok=True)
    draw(256).save(png)
    print(f"wrote {ico.relative_to(ROOT)} and {png.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
