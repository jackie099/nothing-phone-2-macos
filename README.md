# macOS on the Nothing Phone (2)

The sources of our port of macOS 27.3 to the Nothing Phone (2) (codename `pong`, Snapdragon 8+ Gen 1, SM8475). It is a board for
[UniXNU](https://github.com/UniXNU/UniXNU): Apple's open XNU kernel, built for other chips, with drivers for the hardware in between. macOS itself
comes unchanged from Apple's restore image and is not here.

The phone starts to the normal macOS desktop on its own screen, with touch, a graphics driver for Metal, Wi-Fi, sound, cameras and system sleep.

> [!CAUTION]
> This is an experiment, without any warranty. It writes to the phone's storage and controls its clocks, voltages, charging and radio directly. A mistake
> can cost all data on the phone, and hardware values are measured on **one** phone. Read "Before you try anything" first.

There is another port for the same phone, [Chengdong-Yu/UniXNU-pong](https://github.com/Chengdong-Yu/UniXNU-pong). It has mobile data and USB devices, which
ours has not, and several parts here come from it.

## What works

State of 31 December 2026, on one phone with 12 GB of memory.

| Part | State |
|---|---|
| Start, 8 cores, all CPU clocks | works; started from a computer into memory (`fastboot boot`), nothing is flashed |
| Storage (UFS) | works: read-only system, permanent user data on a partition of its own |
| Screen, 1080x2412 | works: up to about 115 pictures a second, slower while nothing moves, all directions, automatic brightness, True Tone, Night Shift, the panel's measured colours |
| Graphics (Adreno 730) | works: Metal through [NativeMetal](https://github.com/UniXNU/NativeMetal), windows, Safari, WebGL, games of macOS. A single very long job still holds up the desktop |
| Touch | works, with gestures; on-screen keyboard from the OPPO project |
| Wi-Fi | works: 2.4 and 5 GHz, Wi-Fi 6 (80 MHz, two antennas), WPA2 (also mixed with WPA), joined from System Settings, about 300 Mbit/s. A connection on which nothing comes back any more is noticed and repaired. WPA3 with a password (SAE, protected goodbyes) is there, but so far only a made-up access point has been joined with it. Not there: networks with a user name (802.1X). Open networks not tried |
| Bluetooth | works: finding and pairing. Bluetooth sound not tried |
| Loudspeakers, microphones, vibration motor | work |
| Cameras: ultrawide, main, front | work for apps, 30 pictures a second, one at a time |
| Video decoder | works: H.264, HEVC and VP9 up to 4K. Larger films, HEVC 4:2:2 and 4:4:4 and ProRes play on the processor. H.264 with 10 bits or 4:2:2 does not play: macOS has no decoder for it outside Apple's own chip |
| Battery | works: level, health, charge limit from System Settings |
| Sleep | works: the power key turns the screen off and on, a touch does not. Deep sleep of the whole system works with the clock's alarm; waking it with the power key is not tried |
| Rotation, light sensor, torch, lights on the back | work. Distance sensor, gyroscope and compass are not used |
| USB | works as a device: console and network to a computer. As a host, for sticks and keyboards: starts, not reliable |
| AirDrop | not yet: its radio link listens beside the normal Wi-Fi, no transfer so far; off |
| Fingerprint sensor | takes pictures; not connected to Touch ID |
| Mobile network, GPS, NFC, video encoder | nothing |
| Secure Enclave | none. Keys are kept by software and are **not** protected when the phone is lost |

Not tried: shutting down from the menu, a USB stick, printers, Time Machine to a real disk, AirPlay to a real receiver.

## What is where

| Path | What |
|---|---|
| `image/` | The board: drivers (`package/`), changes to UniXNU's patches (`patches/`), changed files of Apple's kernel (`xnu/`), the checks of a finished image (`scripts/`) |
| `phone/` | What is installed in macOS on the phone: camera extension, sound plug-ins, sensors, rotation, menu-bar app, start scripts |
| `tests/` | Tests that run on a Mac without a phone, most of them for one driver against a model of the hardware. A few need the phone's firmware or Linux' sources and say so |
| `mesa/pong.patch` | Our changes to Mesa's shader compiler, for the Metal driver |
| `docs/` | How the larger parts work, and what comes from which project |
| `build.py`, `build/` | Our way to a finished image, see below |

The Metal driver is a [fork of NativeMetal](https://github.com/jackie099/NativeMetal/tree/pong) in a repository of its own.

## Can I build it?

**Not from this repository alone.** It is here to be read, compared and taken from. `build.py` drives our own build host, and these are missing on purpose
or because they are not ours to give:

- macOS: from Apple, for you to get. Whether and where you may run it is between you and Apple's licence.
- Firmware for the graphics chip, Wi-Fi, Bluetooth, sensors, sound, video and the fingerprint sensor: it is on every phone; take it from your own.
- The register tables of the cameras: `phone/camera/make_tables.py` makes them from your phone's files.
- Keys for signing the system volume, and the phone's own numbers: `docs/your-own-phone.md` has the places.
- Our build host's scripts around UniXNU, and the shaders compiled in advance.

Comments sometimes name files in `notes/` or `tools/`. Those are our working notes and helpers, which are not published (yet).

## Before you try anything

- Only for the Nothing Phone (2), model with SM8475. Not for the Phone (1), (2a) or other phones with this chip.
- The bootloader has to be unlocked, which wipes the phone. Save everything first, also the `persist` partition: it has the calibration of the fingerprint sensor.
- Start images only with `fastboot boot`. Never flash one, and never to `userdata`, `boot` or `super`.
- macOS needs a partition of its own. **The kernel writes to fixed block numbers and does not look at partition names.** They are different on every phone.
  Nothing that touches the storage builds until you have put yours in and said so; do not take out the marker, capacity and signature checks that then protect the rest.
- Never use UniXNU's own `userdata` command or its flashing hint with this board: `userdata` is where Android keeps your data.
- The debugging arguments `pong-usb`, `pong-run`, `pong-dbg` and `pong-inject` give anybody with a cable full control of the phone. They are off here.
- Never read the registers of GPIO 28 to 31 or of the block at 0x17d90000: the phone resets at once.
- The scripts in `phone/` belong on the phone. On a real Mac they do harm.

## Licence

BSD-2-Clause-Patent, unless a file says otherwise: some are GPL-2.0-only, MIT, BSD-2-Clause, or Apple's under the Apple Public Source License 2.0.
[`NOTICE.md`](NOTICE.md) has the origins, [`LICENSES/`](LICENSES) the texts. **Sources only:** a finished image joins GPL code with Apple's closed drivers. Nobody may
hand that out, so please do not ask for one and do not publish one.

Thanks to the people of UniXNU, UniXNU-sheng, UniXNU-pong, the OPPO Pad Mini and OnePlus Pad 2 Pro ports, and to Linux, postmarketOS and Mesa.
Not connected with Apple, Nothing or Qualcomm.
