# Roommate logo and icons

`logo.svg` is the source: one black path. Every other file here, and the app's icon and logos in
`apps/Roommate Swift/Roommate VPN/Assets.xcassets` and those in
`apps/Roommate Browser/common/icons`, `apps/Roommate Qt/icons` and
`apps/Roommate Android/app/src/main/res`, is made from it. After
changing the logo or a colour, make them again in every size.

| | Colour | Background (icon, top → bottom) |
|---|---|---|
| Client | `#219E78` | `#2DBA8E` → `#15785A` |
| Server | `#1A8CA8` (seawave) | `#2AAAC6` → `#116A85` |

Two states for each: **connected**, the solid logo (`roommate-*-connected.svg`), and **not
connected**, its outline (`roommate-*-disconnected.svg`). `roommate-*-icon.svg` is the white logo
on its background, full square (iOS rounds the corners itself); the macOS app icon has its own
rounded square.
