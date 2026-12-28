# What runs on the phone beside the image

Installed by hand on the phone's Data volume; an image does not carry them.

| Here | On the phone | What |
|---|---|---|
| `pong-desktop-up.sh` | `/usr/local/libexec/`, root cron, every minute | Once per start: turns on panel sleep, power key, LTPO, memory and CPU clocks, fast disk writes, sensors, microphone |
| `pong-video-up.sh` | `/usr/local/libexec/`, root cron, `@reboot` | Video decoder on before the login screen's film starts: a program that starts earlier decodes on the processor for as long as it lives. Pause: `/private/var/tmp/pong-video.pause` |
| `pong-panel-up.sh` | `/usr/local/libexec/`, root cron, every minute | Once per start, before `pong-desktop-up.sh`: native brightness, 60 s after the start |
| `pong-wifi-rejoin.sh` | `/usr/local/libexec/`, root cron, every minute | Joins the stored network again when Wi-Fi is on but idle (state 14) |
| `pong-bt-nudge.sh` | `/usr/local/libexec/`, root cron, every minute | Once per start: Bluetooth daemon again when the radio came too late |
| `lockkeyboard/` | `/usr/local/libexec/pong-lockkeyboard`, `/Library/LaunchAgents/org.unixnu.pong-lockkeyboard.plist` | Apple's on-screen keyboard while the screen is locked, and only then: PongKeyboard cannot appear there. `build.sh /ABSOLUTE/OUT`. Log: `~pong/Library/Logs/pong-lockkeyboard.log` |
| `camera/` | `/Library/PongCamera/` and its launchd job | Camera extension for all apps. Its digest is pinned in the image |
| `microphone/` | `/Library/Audio/Plug-Ins/HAL/PongMicrophone.driver` | Core Audio plug-in |

Kept elsewhere, because it is a tool of the Mac side or not only ours: the shell agent (`../../tools/pong-agent`), the sensor program with Qualcomm's private files
(`../../notes/opus-sensors`), the touch keyboard of the OPPO project (`../../notes/astra-osk1`).
