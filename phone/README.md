# What runs on the phone beside the image

Installed by hand on the phone's Data volume; an image does not carry them.

| Here | On the phone | What |
|---|---|---|
| `pong-desktop-up.sh` | `/usr/local/libexec/`, root cron, every minute | Once per start: turns on panel sleep, power key, LTPO, memory and CPU clocks, fast disk writes, sensors, microphone |
| `pong-video-up.sh` | `/usr/local/libexec/`, root cron, `@reboot` | For images before 29 December 2026: video decoder on. Newer ones do it by themselves once the disk is there, before the login screen's film asks. Pause, for both: `/private/var/tmp/pong-video.pause` |
| `pong-panel-up.sh` | `/usr/local/libexec/`, root cron, every minute | Once per start, before `pong-desktop-up.sh`: native brightness, 30 s after the start at the earliest |
| `pong-wifi-rejoin.sh` | `/usr/local/libexec/`, root cron, every minute | Joins the stored network again when Wi-Fi is on but idle (state 14) |
| `pong-bt-nudge.sh` | `/usr/local/libexec/`, root cron, every minute | Once per start: Bluetooth daemon again when the radio came too late |
| `pong-battery-empty.sh` | `/usr/local/libexec/`, root cron, every minute | Shuts macOS down at 1 % without a cable, before the phone dies in the middle of a write |
| `lockkeyboard/` | `/usr/local/libexec/pong-lockkeyboard`, `/Library/LaunchAgents/org.unixnu.pong-lockkeyboard.plist` | Apple's on-screen keyboard while the screen is locked, and only then: PongKeyboard cannot appear there. `build.sh /ABSOLUTE/OUT`. Log: `~pong/Library/Logs/pong-lockkeyboard.log` |
| `camera/` | `/Library/PongCamera/` and its launchd job | Camera extension for all apps. The image starts only the one whose digest (`out/camera/cdhash`) is in `image/scripts/verify-pong-root-image.py`, twice; the trust list follows it (`build/programs.py`). While `/private/var/tmp/pong-camera-picture.pause` exists, a camera that starts shows pictures without the noise reduction |
| `sensors/` | `/private/var/root/.pong-sensors/bin/` | Talks to the sensor DSP: turns the desktop with the phone and gives macOS the light sensor. `build.sh /ABSOLUTE/OUT`. Qualcomm's files beside it are private and stay in `../../notes/opus-sensors` |
| `menu/` | `/Applications/PongMenu.app`, `/Library/LaunchAgents/org.unixnu.pongmenu.plist` | The phone's own switches in the menu bar: torch, lights on the back, rotation lock (`kern.pong_torch`, `kern.pong_glyph`, `kern.pong_rotation_lock`). `build.sh` |
| `display/DisplayProductID-756e6b6e` | `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610/` | The panel's measured colours, so that macOS does not take it for a P3 panel. `../docs/colours.md` |
| `finger/` | `/private/var/root/.pong-finger/pong-finger`, `/usr/local/bin/pong-finger-screen` | Fingerprint sensor under the display: tool and what the finger sees. `build.sh /ABSOLUTE/OUT`. `../docs/finger.md` |
| `microphone/` | `/Library/Audio/Plug-Ins/HAL/PongMicrophone.driver` | Core Audio plug-in |
| `rotate/` | `/usr/local/bin/pong-rotate` | Turns the desktop and tells the speakers which one is on the left |
| `speaker/` | `/Library/Audio/Plug-Ins/HAL/PongSpeaker.driver` | Core Audio plug-in: left and right, and the moment each frame is due |

In the first minutes after a start root's crontab also runs `pong-panel-up.sh` and `pong-desktop-up.sh` every 2 s, so that the power key works about 40 s after the desktop is there and not
only at the second full minute. A lock (`/private/var/run/pong-up.lock`) lets one of the two run at a time. The line:

    @reboot n=0; while [ $n -lt 120 ]; do /usr/local/libexec/pong-panel-up.sh; /usr/local/libexec/pong-desktop-up.sh; n=$((n+1)); sleep 2; done >/dev/null 2>&1 # pong-start-loop

Kept elsewhere, because it is a tool of the Mac side or not only ours: the shell agent (`../../tools/pong-agent`), the touch keyboard of the OPPO project (`../../notes/astra-osk1`).
