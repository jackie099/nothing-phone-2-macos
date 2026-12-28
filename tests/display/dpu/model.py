"""How WindowServer picks its first mode, and what the build does to the display driver.
   python3 -I model.py PACKAGE NativeLegacyDisplay.cpp      the finished board files, UniXNU's unpatched driver

The rules are read from SkyLight and QuartzCore 26C5035r (update_framebuffer_locked, physical_size, GenerateModeListForDisplay, default_mode).
They were checked against the phone: 197 dpi on 540x1206 gives today's 1x desktop, 394 dpi on 1080x2412 gave the tiny 1x desktop of the
first images (notes/macos-pong-plan.md)."""
from pathlib import Path
import re, subprocess, sys, tempfile
package, driver = map(Path, sys.argv[1:3])


def centimetres(width, dpi):
    return (width * 254 // dpi + 50) // 100     # publishDisplayAttributes, MaxHorizontalImageSize


def default(width, height, cm):
    inch = cm / 2.54
    if inch <= 6.5: inch = width / 72
    ppi = width / inch
    target = ppi if abs(ppi - 110) < abs(ppi / 2 - 110) else ppi / 2
    modes = [(w, h, s) for w, h in {(width, height), (width // 2, height // 2)} for s in (1, 2)
             if s == 1 or min(w, h) // 2 > 524 and max(w, h) // 2 >= 800]
    w, h, s = min(modes, key=lambda m: (abs(m[0] / m[2] / inch - target), -m[0]))
    return w // s, h // s, s


probe = (package / 'PongLegacyDisplayProbe.cpp').read_text()
sharp, old = map(int, re.search(r'uint32_t dotsPerInch\(\) \{ return PongMode::zoom\(\) == 1 \? (\d+) : (\d+); \}', probe).groups())
assert default(1080, 2412, centimetres(1080, sharp)) == (540, 1206, 2)
assert default(540, 1206, centimetres(540, old)) == (540, 1206, 1)
assert default(1080, 2412, centimetres(1080, 394)) == (1080, 2412, 1)
good = [cm for cm in range(1, 61) if default(1080, 2412, cm) == (540, 1206, 2)]
assert centimetres(1080, sharp) in good and good == list(range(good[0], good[-1] + 1))
print(f'PASS default mode: {sharp} dpi = {centimetres(1080, sharp)} cm -> 540x1206 points at 2x ({good[0]}..{good[-1]} cm do); {old} dpi on 540x1206 -> 1x as today; '
      '394 dpi on 1080x2412 -> 1080x2412 at 1x, the old failure')
with tempfile.TemporaryDirectory() as t:
    copy = Path(t) / 'NativeLegacyDisplay.cpp'
    copy.write_bytes(driver.read_bytes())
    for name in ('PongVsync.patch', 'PongScale.patch', 'PongSnap.patch'):
        subprocess.run(['git', 'apply', '--no-index', '--whitespace=error-all', str(package / name)], cwd=t, check=True)
    text = copy.read_text()
assert '(width*254ULL/pitch+50)/100' in text or '(width*254/pitch+50)/100' in text or re.search(r'width\s*\*\s*254\w*\s*/\s*pitch\s*\+\s*50\)\s*/\s*100', text)
assert text.count('PongMode::tag(uuid);') == 1 and text.count('const bool nativeFull=width==pw && height==ph && !PongMode::logical(width,height) &&') == 1
at = text.index('static void containerID(uint8_t uuid[16]) {')
assert at < text.index('PongMode::tag(uuid);') < text.index('void publishDisplayContainer(', at) and text.count('containerID(x+8)') == text.count('containerID(u)') == 1
print('PASS the driver patches apply; one UUID for IOMFBUUID and the EDID container; no direct or GPU copy path on either raster')
