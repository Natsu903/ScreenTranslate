"""Crop a 2x2 4K icon sprite sheet into transparent PNGs and multi-size Windows ICOs."""

from __future__ import annotations

from collections import deque
from pathlib import Path
from PIL import Image


def is_near_white(r: int, g: int, b: int, min_luma: int = 232, max_chroma: int = 20) -> bool:
    return min(r, g, b) >= min_luma and (max(r, g, b) - min(r, g, b)) <= max_chroma


def remove_exterior_white(quad: Image.Image) -> Image.Image:
    rgba = quad.convert("RGBA")
    w, h = rgba.size
    px = rgba.load()
    visited = bytearray(w * h)
    q: deque[tuple[int, int]] = deque()

    def try_push(x: int, y: int) -> None:
        idx = y * w + x
        if visited[idx]:
            return
        r, g, b, a = px[x, y]
        if a == 0 or is_near_white(r, g, b):
            visited[idx] = 1
            q.append((x, y))

    for x in range(w):
        try_push(x, 0)
        try_push(x, h - 1)
    for y in range(h):
        try_push(0, y)
        try_push(w - 1, y)

    while q:
        cx, cy = q.popleft()
        px[cx, cy] = (0, 0, 0, 0)
        if cx > 0:
            try_push(cx - 1, cy)
        if cx + 1 < w:
            try_push(cx + 1, cy)
        if cy > 0:
            try_push(cx, cy - 1)
        if cy + 1 < h:
            try_push(cx, cy + 1)

    # Soften 1-pixel anti-aliased fringe adjacent to cleared exterior
    for y in range(1, h - 1):
        for x in range(1, w - 1):
            idx = y * w + x
            if visited[idx]:
                continue
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            if is_near_white(r, g, b, min_luma=210, max_chroma=28):
                adj_bg = (
                    visited[idx - 1]
                    or visited[idx + 1]
                    or visited[idx - w]
                    or visited[idx + w]
                )
                if adj_bg:
                    luma = (r + g + b) / 3.0
                    alpha = int(max(0.0, min(255.0, (245.0 - luma) / 35.0 * 255.0)))
                    px[x, y] = (r, g, b, alpha)

    return rgba


def center_on_square(img: Image.Image, canvas_size: int = 512, pad_ratio: float = 0.06) -> Image.Image:
    bbox = img.getbbox()
    if bbox is None:
        return Image.new("RGBA", (canvas_size, canvas_size), (0, 0, 0, 0))
    cropped = img.crop(bbox)
    cw, ch = cropped.size
    side = max(cw, ch)
    pad = int(round(side * pad_ratio))
    sq_side = side + 2 * pad
    square = Image.new("RGBA", (sq_side, sq_side), (0, 0, 0, 0))
    square.paste(cropped, ((sq_side - cw) // 2, (sq_side - ch) // 2), cropped)
    return square.resize((canvas_size, canvas_size), Image.Resampling.LANCZOS)


def save_ico(master: Image.Image, out_path: Path, sizes: list[int]) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    # Pillow's ICO writer generates all requested sizes cleanly from the high-res RGBA master
    master.save(
        out_path,
        format="ICO",
        sizes=[(s, s) for s in sizes],
    )


def main() -> None:
    root = Path(__file__).resolve().parent.parent
    raw_dir = root / "assets" / "icons" / "raw"
    raw_files = sorted(raw_dir.glob("*.png"), key=lambda p: p.stat().st_mtime, reverse=True)
    if not raw_files:
        raise FileNotFoundError(f"No raw PNG sprite sheet found in {raw_dir}")

    sheet = Image.open(raw_files[0]).convert("RGBA")
    sw, sh = sheet.size
    hw, hh = sw // 2, sh // 2
    print(f"Loaded sprite sheet: {raw_files[0].name} ({sw}x{sh})")

    quads = {
        "app": sheet.crop((0, 0, hw, hh)),
        "tray": sheet.crop((hw, 0, sw, hh)),
        "tray_active": sheet.crop((0, hh, hw, sh)),
        "brand": sheet.crop((hw, hh, sw, sh)),
    }

    masters: dict[str, Image.Image] = {}
    for name, qimg in quads.items():
        clean = remove_exterior_white(qimg)
        masters[name] = center_on_square(clean, canvas_size=512, pad_ratio=0.05)

    icons_dir = root / "assets" / "icons"
    res_dir = root / "apps" / "host" / "resources"
    web_pub = root / "ui" / "web" / "public"
    icons_dir.mkdir(parents=True, exist_ok=True)
    res_dir.mkdir(parents=True, exist_ok=True)
    web_pub.mkdir(parents=True, exist_ok=True)

    masters["app"].resize((256, 256), Image.Resampling.LANCZOS).save(icons_dir / "app_icon_256.png")
    masters["tray"].resize((64, 64), Image.Resampling.LANCZOS).save(icons_dir / "tray_icon_64.png")
    masters["tray_active"].resize((64, 64), Image.Resampling.LANCZOS).save(icons_dir / "tray_active_64.png")
    masters["brand"].resize((256, 256), Image.Resampling.LANCZOS).save(icons_dir / "brand_badge_256.png")
    masters["app"].resize((64, 64), Image.Resampling.LANCZOS).save(web_pub / "favicon.png")

    save_ico(masters["app"], res_dir / "app.ico", [16, 24, 32, 48, 64, 128, 256])
    save_ico(masters["tray"], res_dir / "tray.ico", [16, 24, 32, 48, 64])

    print("Successfully built all PNG and ICO icon assets.")


if __name__ == "__main__":
    main()
