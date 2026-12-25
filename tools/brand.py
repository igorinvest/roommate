#!/usr/bin/env python3
"""Makes every logo and icon file from docs/brand/logo.svg (one black path).

  tools/brand.py          needs rsvg-convert (brew install librsvg, or MacPorts librsvg)

Writes:
  docs/brand/roommate-{client,server}-{connected,disconnected}.svg   the logo in colour, two states
  docs/brand/roommate-{client,server}-icon.svg / -icon-1024.png      app icon: logo on its background
  apps/Roommate Swift/.../AppIcon.appiconset                         client icon, macOS sizes and iOS
  apps/Roommate Swift/.../Logo{Connected,Disconnected}.imageset      template logos for the app's UI
  apps/Roommate Swift/.../MenuBar{Connected,Disconnected}.imageset   18 pt template logos (macOS menu bar)
"""
import json
import math
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BRAND = os.path.join(ROOT, "docs", "brand")
ASSETS = os.path.join(ROOT, "apps", "Roommate Swift", "Roommate VPN", "Assets.xcassets")

# Client: the green of the app's connect switch. Server: seawave, bluer than the client.
COLORS = {
    "client": {"main": "#219E78", "top": "#2DBA8E", "bottom": "#15785A"},
    "server": {"main": "#1A8CA8", "top": "#2AAAC6", "bottom": "#116A85"},
}

src = open(os.path.join(BRAND, "logo.svg")).read()
PATH = re.search(r'<path d="([^"]+)"', src).group(1)
VIEW = 1254
# The source path is drawn in a 0.1 scale, flipped: this places it in the 0..1254 view box.
GROUP = 'transform="translate(0,1254) scale(0.1,-0.1)"'
# Connected: the keyhole hole is filled again in the same colour, leaving a thin even line
# around it. GAP is that line's width in view-box units, wider in the 18 pt menu bar icon.
GAP = 22
GAP_MENU_BAR = 60

# The path has two parts: the house ("M x y ..."), then the keyhole as a hole ("m dx dy ...",
# relative to the house's first point; only c and l follow, both relative).
HOUSE, _key = re.split(r"(?<=z)\s*(?=m)", PATH)


def keyhole_points(steps=24):
    """The keyhole as a polygon in path units: curves flattened, absolute points."""
    hx, hy = (float(v) for v in re.match(r"M\s*(-?[\d.]+)\s+(-?[\d.]+)", HOUSE).groups())
    tokens = re.findall(r"[a-zA-Z]|-?[\d.]+", _key)
    assert tokens[0] == "m"
    x, y = hx + float(tokens[1]), hy + float(tokens[2])
    pts, cmd, nums = [(x, y)], None, []
    for t in tokens[3:] + ["z"]:
        if not t.isalpha():
            nums.append(float(t))
            continue
        size = 6 if cmd == "c" else 2
        for i in range(0, len(nums), size):
            g = nums[i:i + size]
            if cmd == "c":
                p1, p2, p3 = (x + g[0], y + g[1]), (x + g[2], y + g[3]), (x + g[4], y + g[5])
                for k in range(1, steps + 1):
                    u = k / steps
                    a, b, c, d = (1 - u) ** 3, 3 * u * (1 - u) ** 2, 3 * u * u * (1 - u), u ** 3
                    pts.append((a * x + b * p1[0] + c * p2[0] + d * p3[0], a * y + b * p1[1] + c * p2[1] + d * p3[1]))
                x, y = p3
            elif cmd == "l":
                x, y = x + g[0], y + g[1]
                pts.append((x, y))
        cmd, nums = t, []
    clean = []
    for p in pts:
        if not clean or math.dist(p, clean[-1]) > 1:
            clean.append(p)
    if math.dist(clean[0], clean[-1]) <= 1:
        clean.pop()
    return clean


def inset(points, d):
    """The polygon moved inwards by d on every side (miter joins)."""
    n = len(points)
    area = sum(points[i][0] * points[(i + 1) % n][1] - points[(i + 1) % n][0] * points[i][1] for i in range(n))
    sign = 1 if area > 0 else -1

    def shifted(i):
        (x1, y1), (x2, y2) = points[i], points[(i + 1) % n]
        length = math.hypot(x2 - x1, y2 - y1)
        nx, ny = -(y2 - y1) / length * sign, (x2 - x1) / length * sign
        return (x1 + nx * d, y1 + ny * d), (x2 - x1, y2 - y1)

    edges = [shifted(i) for i in range(n)]
    out = []
    for i in range(n):
        (p, r), (q, s) = edges[i - 1], edges[i]
        cross = r[0] * s[1] - r[1] * s[0]
        if abs(cross) < 1e-9:
            out.append(q)
            continue
        t = ((q[0] - p[0]) * s[1] - (q[1] - p[1]) * s[0]) / cross
        out.append((p[0] + t * r[0], p[1] + t * r[1]))
    return out


def filled_keyhole(gap):
    """The inner keyhole for the connected state, gap view-box units inside the hole."""
    pts = inset(keyhole_points(), gap * 10)
    return "M" + " L".join(f"{x:.0f} {y:.0f}" for x, y in pts) + " z"


def connected(fill, gap=GAP, width=VIEW, height=VIEW):
    """Connected: the house with its keyhole, and the keyhole filled again in the same colour,
    gap inside the hole. One colour, so it also works as a template image."""
    d = f"{PATH} {filled_keyhole(gap)}"
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {VIEW} {VIEW}">\n'
            f'<g {GROUP} fill="{fill}" fill-rule="evenodd"><path d="{d}"/></g>\n</svg>\n')


def logo(fill, outline=None, width=VIEW, height=VIEW):
    """The original logo: solid in fill, or (outline = stroke width in view-box units) an outline."""
    if outline:
        paint = f'fill="none" stroke="{fill}" stroke-width="{outline * 10}" stroke-linejoin="round"'
    else:
        paint = f'fill="{fill}"'
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {VIEW} {VIEW}">\n'
            f'<g {GROUP} {paint}><path d="{PATH}"/></g>\n</svg>\n')


def icon(c, mac):
    """1024 x 1024 icon: the white logo on a gradient. iOS: full square (the system rounds it).
    macOS: Apple's grid, an 824 rounded square with a shadow, transparent around it."""
    if mac:
        x, size, radius = 100, 824, 185
        shadow = ('<filter id="s" x="-20%" y="-20%" width="140%" height="140%">'
                  '<feDropShadow dx="0" dy="10" stdDeviation="14" flood-opacity="0.3"/></filter>')
        plate = f'<rect x="{x}" y="{x}" width="{size}" height="{size}" rx="{radius}" fill="url(#g)" filter="url(#s)"/>'
    else:
        x, size, shadow = 0, 1024, ""
        plate = '<rect width="1024" height="1024" fill="url(#g)"/>'
    mark = size * 0.68
    off = x + (size - mark) / 2
    scale = mark / VIEW
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024" viewBox="0 0 1024 1024">\n'
            f'<defs><linearGradient id="g" x1="0" y1="0" x2="0" y2="1">'
            f'<stop offset="0" stop-color="{c["top"]}"/><stop offset="1" stop-color="{c["bottom"]}"/></linearGradient>{shadow}</defs>\n'
            f'{plate}\n'
            f'<g transform="translate({off:.1f},{off + size * 0.01:.1f}) scale({scale:.5f})">'
            f'<g {GROUP} fill="#ffffff"><path d="{PATH}"/></g></g>\n</svg>\n')


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def png(svg_path, out, size):
    subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), "-o", out, svg_path], check=True)


def imageset(name, svg, template=True):
    d = os.path.join(ASSETS, f"{name}.imageset")
    write(os.path.join(d, f"{name}.svg"), svg)
    props = {"preserves-vector-representation": True}
    if template:
        props["template-rendering-intent"] = "template"
    write(os.path.join(d, "Contents.json"), json.dumps(
        {"images": [{"filename": f"{name}.svg", "idiom": "universal"}],
         "info": {"author": "xcode", "version": 1}, "properties": props}, indent=2) + "\n")


def main():
    for who, c in COLORS.items():
        write(os.path.join(BRAND, f"roommate-{who}-connected.svg"), connected(c["main"]))
        write(os.path.join(BRAND, f"roommate-{who}-disconnected.svg"), logo(c["main"], outline=36))
        svg = os.path.join(BRAND, f"roommate-{who}-icon.svg")
        write(svg, icon(c, mac=False))
        png(svg, os.path.join(BRAND, f"roommate-{who}-icon-1024.png"), 1024)

    # App icon: client colours.
    d = os.path.join(ASSETS, "AppIcon.appiconset")
    tmp = os.path.join(d, ".mac.svg")
    write(tmp, icon(COLORS["client"], mac=True))
    images = []
    for pt in (16, 32, 128, 256, 512):
        for scale in (1, 2):
            name = f"mac-{pt}@{scale}x.png"
            png(tmp, os.path.join(d, name), pt * scale)
            images.append({"filename": name, "idiom": "mac", "scale": f"{scale}x", "size": f"{pt}x{pt}"})
    os.remove(tmp)
    png(os.path.join(BRAND, "roommate-client-icon.svg"), os.path.join(d, "ios-1024.png"), 1024)
    images.insert(0, {"filename": "ios-1024.png", "idiom": "universal", "platform": "ios", "size": "1024x1024"})
    write(os.path.join(d, "Contents.json"), json.dumps({"images": images, "info": {"author": "xcode", "version": 1}}, indent=2) + "\n")

    # In-app logos: templates, coloured by the app. Outline for "not connected".
    imageset("LogoConnected", connected("#000000"))
    imageset("LogoDisconnected", logo("#000000", outline=36))
    # Menu bar: 18 pt, a heavier outline so that it reads at that size.
    imageset("MenuBarConnected", connected("#000000", gap=GAP_MENU_BAR, width=18, height=18))
    imageset("MenuBarDisconnected", logo("#000000", outline=80, width=18, height=18))


if __name__ == "__main__":
    try:
        main()
    except FileNotFoundError:
        sys.exit("rsvg-convert not found: brew install librsvg")
