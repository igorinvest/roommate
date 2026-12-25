# Roommate logo and icons

`logo.svg` is the source: one black path. Every other file here, and the app's icon and logos in
`apps/Roommate Swift/Roommate VPN/Assets.xcassets`, is made from it by `tools/brand.py`. After
changing the logo or a colour, run that script again (it needs `rsvg-convert`).

| | Colour | Background (icon, top → bottom) |
|---|---|---|
| Client | `#219E78` | `#2DBA8E` → `#15785A` |
| Server | `#1A8CA8` (seawave) | `#2AAAC6` → `#116A85` |

Two states for each: **connected**, the solid logo (`roommate-*-connected.svg`), and **not
connected**, its outline (`roommate-*-disconnected.svg`). `roommate-*-icon.svg` is the white logo
on its background, full square (iOS rounds the corners itself); the macOS app icon has its own
rounded square, made by the same script.
