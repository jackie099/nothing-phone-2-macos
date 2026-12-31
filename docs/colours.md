# The panel's colours

The panel is far wider than sRGB and its own white is bluish. macOS was told that it is an sRGB panel, so everything came out garish and cold. Since
31 December 2026 macOS knows the real panel, and the display controller makes its white neutral.

## What the panel can do

From the calibration tables that Android carries for this panel (Visionox NT37705, `qdcm_calib_data_nt37705_*.json`; Nothing's file, not in this
repository). Its table for sRGB and its table for Display P3 were solved separately and lead to the same three primaries within 0.0005.

| | x | y |
|---|---|---|
| Red | 0.6873 | 0.3119 |
| Green | 0.2485 | 0.7175 |
| Blue | 0.1381 | 0.0512 |
| White with all three in full | 0.303 | 0.315 (about 7300 K) |
| White as Android and we show it | 0.3127 | 0.3290 (D65) |

Gamma 2.2. For D65 Android takes back green to 0.989 and blue to 0.885 of the light. Unmeasured by us: these are the maker's numbers, no colorimeter has seen
the phone.

## Who gets told

1. **macOS**: `phone/display/DisplayProductID-756e6b6e` in `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610/`. This is macOS's own
   place for corrections of a display; OPPO's port uses it for its scaling. What the driver publishes has no effect here: for a built-in panel CoreDisplay
   takes primaries close to Display P3 whatever the attributes and the EDID say (tried, both). ColorSync makes the profile "Color LCD" from it, once. After a
   change put the old file in `/Library/ColorSync/Profiles/Displays/` aside and start again.
2. **The display controller**: the white, as the last step of the matrix that also carries Night Shift and True Tone (`PongColour.h`, `White`).
   `kern.pong_colour`: 1 all of it, 2 without the white, 0 no matrix at all.
3. **CoreAnimation**: `IOMFBSupportsICC` = no (`image/scripts/build-pong-display.py`). Without the property it assumes yes and tries, twice per picture of a
   brightness ramp, to load a correction that the driver does not have.

## Checked on the phone

Plain sRGB colours in a window, and what arrived in the picture for the panel. "Wanted" is ColorSync's answer for the profile.

| sRGB | Wanted | In the picture |
|---|---|---|
| 255 0 0 | 225 59 35 | 225 59 35 |
| 0 255 0 | 128 249 81 | 128 249 82 |
| 0 0 255 | 50 19 243 | 51 19 244 |
| 255 255 255 | 255 255 255 | 255 255 255 |
| 204 128 77 | 188 132 86 | 188 132 87 |

Screenshots do not show the white: it comes after the picture.
