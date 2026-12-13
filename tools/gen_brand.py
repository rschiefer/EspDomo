"""Make the web UI's brand files (main/web/brand/) from the logo pack in docs/brand/.

    pip install resvg-py
    python3 tools/gen_brand.py

favicon.svg      the 16-31 px icon on its navy ground (browser tabs are often light)
icon.svg         the app tile (rounded navy square)
logo.svg         the on-navy logo, cropped to the artwork, for the page header
apple-touch-icon.png  180 px, full-bleed navy, artwork inside iOS's rounded mask
icon-512.png     512 px maskable icon (artwork inside the safe circle) for Android
"""
import os
import re

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
SRC = os.path.join(ROOT, "docs", "brand")
OUT = os.path.join(ROOT, "main", "web", "brand")
NAVY = "#14284B"


def read(name):
    return open(os.path.join(SRC, name)).read()


def write(name, data):
    mode = "wb" if isinstance(data, bytes) else "w"
    with open(os.path.join(OUT, name), mode) as f:
        f.write(data)


def inner(svg):
    """the drawing inside the root <svg> element"""
    return re.search(r"<svg[^>]*>(.*)</svg>", svg, re.S).group(1)


def main():
    os.makedirs(OUT, exist_ok=True)
    fav = read("espdomo-favicon.svg")
    write("favicon.svg", '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" width="16" height="16">'
          f'<rect width="16" height="16" rx="3" fill="{NAVY}"/>{inner(fav)}</svg>')
    write("icon.svg", read("espdomo-app-tile.svg").replace(' role="img" aria-label="EspDomo"', ""))
    logo = read("espdomo-logo-on-dark.svg")
    # artwork spans x 45..435, y 45..133 of 481 x 173: keep a small margin
    logo = re.sub(r'viewBox="[^"]*" width="\d+" height="\d+"', 'viewBox="41 41 398 96" width="398" height="96"', logo, count=1)
    write("logo.svg", logo)

    tile = inner(read("espdomo-app-tile.svg"))
    art = re.sub(r"<rect[^>]*/>", "", tile, count=1)  # the drawing without its rounded ground

    def square(size, scale):
        off = 60 * (1 - scale)
        return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 120 120" width="{size}" height="{size}">'
                f'<rect width="120" height="120" fill="{NAVY}"/>'
                f'<g transform="translate({off:.2f} {off:.2f}) scale({scale})">{art}</g></svg>')

    import resvg_py
    write("apple-touch-icon.png", bytes(resvg_py.svg_to_bytes(svg_string=square(180, 0.86))))
    write("icon-512.png", bytes(resvg_py.svg_to_bytes(svg_string=square(512, 0.72))))


main()
