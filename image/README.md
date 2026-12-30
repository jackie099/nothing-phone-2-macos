# The board

A device repository for [UniXNU](https://github.com/UniXNU/UniXNU) (at 45d3308), profile `macos-27.3-26C5035r`: XNU 12377.121.6, arm64e.

| Path | What |
|---|---|
| `board.toml` | partition, boot menu, kernel arguments, device tree entries, fix-ups of macOS programs for this chip |
| `package/` | the drivers. `Ufs` storage, `Gpu` graphics, cameras, video decoder and the way into the secure world, `Panel` and `Pong*` screen, `Touch`, `Wifi` also Bluetooth and AirDrop's link, `Adsp` battery and sound, `Slpi` and `Light` sensors, `Lights` torch, lights and vibration, `Usb`, `Sleep`, `Smp`, `KeyStore` |
| `patches/` | patches for Apple's kernel and UniXNU's parts, in the order of `series` |
| `xnu/` | whole files of Apple's kernel that replace the original ones |
| `firmware/` | changes to [uefi-pong](https://github.com/Chengdong-Yu/uefi-pong), the UEFI that starts the kernel |
| `scripts/` | build steps and `verify-pong-root-image.py`, which checks a finished image |
| `dts/` | device tree for UniXNU |

Most drivers have a switch and a status in `sysctl kern.pong_*`.

Rules that the hardware taught us: GPIO 28 to 31 belong to the secure world, reading their registers resets the phone, and so does the block at 0x17d90000. Display registers in the
gaps between its blocks must not be read. As far as we know, no voltage, clock or current here is above what the maker's kernel uses.
