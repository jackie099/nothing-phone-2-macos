# USB, radio, sound, battery, video, camera, sensors: ours against UniXNU's

State of 2026-12-29. Read in the code, not in descriptions. "Proven" means seen on our phone.

| Short name | Repository | Commit |
|---|---|---|
| C | Chengdong-Yu/UniXNU-pong, the same phone | 93c2abb, 2026-12-27 |
| S | UniXNU-sheng, SM8550 tablet | 10ff217 |
| | Ath12kWifi / QcaBluetooth / QcomDwc3 | 247804b / 2e10ce0 / 7a21e1b |
| | QcomIris / QcomCamera / NativeIOA2Audio / QcomQshSensors | 3944d59 / 8d4d131 / 7811db0 / 6fd6328 |

## Table

| Part | Ours | Theirs | Verdict |
|---|---|---|---|
| USB, device | `package/Usb/PongUsb.cpp`: console and network to the Mac, proven every day | C `drivers/PongUsb`: serial port; the port is either device or host | **keep ours**: the internet and the console run over it |
| USB, host | nothing until now | C `drivers/PongUsb` (`PongUsbHost.cpp` on Apple's `AppleUSBXHCI`, `PongUsbUcsi`, PHY, SMMU). Their README: works | **theirs taken**, beside our device mode, off. See below |
| Wi-Fi | `package/Wifi` on the older shared station code of Ath12kWifi. Proven: WPA2 with a password, renewal of the group key (11 times, 150 of 150 pings), 318 Mbit/s, restart after a firmware crash, joining from macOS' own menu, real width, speed, mode and country in System Information. A scan visits only the channels macOS names (sheng's `WifiScan.h` and `WifiScanPolicy.h`): the router answers 2.8 s after a wake, before 3.9 s. OPPO's watch over a connection on which nothing comes back (`Opd2515WifiWatch.h`, unchanged; `Watch.h` ties it to this driver): with a wrong key put in on purpose the phone joined again after 24 s, without it the link stayed dead. A scan while connected fills the list of networks (until 31 December it only emptied it). **Both antennas:** the older station code passes the band's SM power save field on in its association request, so access points send one stream; with the field at "disabled", as Linux has it, two (780 instead of 542 Mbit/s in the air). C has the same code. **Wi-Fi 6** (`He.inc`: what both can, the network's color, its rules for many at once): `ax/2/11`, from the router 147 Mbit/s with one connection and 304 with four, before 43 and 160. **The network's rules for sending** (`Rules.inc`: WMM, protection of old devices) and each packet as the kind macOS marks it (`Ath12kWifi` and C send everything as the usual one). **macOS's own queues:** the interface pulls (`configureOutputPullModel`, kinds apart) and the radio gets what it finishes in 20 ms. Pushed at, its firmware threw up to 80 % of a fast sender away and pings beside it were lost; now none is, and they take 15 instead of 35 ms. Packets are counted for Activity Monitor: `IONetworkStats` is the driver's to count, sheng and OPPO leave it at 0. Networks without a password: against a made-up access point only. **WPA3 with a password** (`Sae.inc`, only where no pre-shared key is offered; a network with both is joined with WPA2 as before): the sums are OPPO's `Opd2515Sae.h`, unchanged, checked with vectors of others and an access point written in Python; the exchange, protected management frames, the key for goodbyes to everybody (checked here, ath11k leaves that to Linux) and the question whether the access point still knows us follow Linux; against a made-up access point only. Any program may ask whether the radio is on and how good the link is; programs with Apple's right to the driver also for the network and the country; changes need an administrator | C `drivers/PongWifi`: same older code, WPA2 and 5 GHz; README: WPA3 not repaired. Ath12kWifi today: Linux' whole wireless stack with wpa_supplicant, 802.1X open (#24), WCN6855 only scanning (#12, open) | **keep ours**: theirs only scans on this chip. |
| AirDrop's radio link (AWDL) | `Awdl.cpp`, `ath11k/Awdl*` and `pong_wifi_awdl.py`: what ath11k and our worker need; `kern.pong_awdl`, off. On the phone since 31 December: listens on all three channels beside the normal link, no packet lost; no neighbour heard yet | Ath12kWifi 247804b (`nw_awdl_bridge.c`, `nw_awdl_proto.c`, `nw_p2p_awdl.c`) and UniXNU-sheng d08f67e (`WifiAwdl.cpp`, its interface in `ShengEthernet.cpp`); README: AirDrop works for "Everyone" | **theirs taken** as it is, by digest, from `legacy/awdl` of the build host's track; design and steps: `notes/awdl` |
| Bluetooth | `BtStream.h`, `BtTty.c`: never drops an event (it holds the line when full). Proven: pairing, LE scan and advertising, 8 instead of 876 wake-ups/s. Pacing beside Wi-Fi already comes from QcaBluetooth | QcaBluetooth 2e10ce0; C `PongMacBluetooth.cpp`, not in their README's table | **keep ours**; one fix waits for a test, see "Closed points" |
| Speaker | HAL plug-in over a ring in the kernel (`phone/speaker`), left and right on the earpiece and the bottom loudspeaker by the turn of the desktop, level cap, 80 ms after macOS's device clock (kept by the kernel from the plug-in's mark). Proven: both sides by microphone, schedule within one frame, no short buffer | C `PongAudio.cpp`, `PongMacAudioService.cpp`: device in the kernel, stereo, the maker's amplifier profiles, also the earpiece. README: "runs" | **keep ours** (cap, proven); the address, slot and side of the earpiece are the same as theirs |
| Microphone | `phone/microphone`: three microphones, 38 to 45 dB, steps 1 to 7 proven | C `PongCapture.h`, `PongWcd938.h`: one channel, 48 kHz | **keep ours** |
| Sound for iOS | no use | NativeIOA2Audio: bindings of iOS 27 only | not for macOS |
| Battery | `package/Adsp/Battery.*`: charge, voltage, current, temperature, cable. Proven, sign of the current and unit of the temperature included | C `PongBattery.cpp`, `ShengBattmgr.c`: also time left, cycles, capacities, charger. Wrong for this firmware: sign of the current, temperature times ten | **single fix taken**: the additional readings, in our driver |
| Video decoder | `package/Gpu/Iris`: H.264, HEVC and VP9, 8 and 10 bits, 4K. Proven: 3200 pictures right, 0 wrong | C `PongIris2.cpp` under the shared QcomIris: the same three. The shared code also has AV1 and encoders, both for SM8550: Iris 2 has no AV1, and the encoder is compiled out in C | **keep ours**. The answer "HEVC can be played" (#8) is in since ea2bfdf |
| Camera | `package/Gpu/PongCamera*`, `phone/camera`: three cameras, 30 pictures/s, exposure and gain in the sensor in whole flicker periods, white balance, BT.709 | QcomCamera: SM8550's receiver, brightening after the fact. C has no camera | **keep ours** |
| Sensors | `package/Slpi` and a daemon: 68 sensors found; light, distance and acceleration proven; automatic brightness, rotation | C `PongSlpi.cpp`: the same five kinds in the I/O registry, light to CoreBrightness. QcomQshSensors: the same protocol, shared | **keep ours**: rotation and brightness hang on our daemon |
| Camera's pictures | noise, bad pixels, sharpness: `phone/camera/OPDPicture.h`, `OPDRawHdIsp.h` from OPPO #456 and #453, changes marked "pong"; exposure: `auto.c` after OPPO #455 (`Opd2515CameraExposure.h`) | C has no camera | taken 31 December. Less noise only from a gain of 4 until it falls below 3: 78 ms of all cores for 1920x1080 instead of 11. Our plain sRGB curve stays, no extra contrast, no lens shading. Exposure: a written value is in the header of picture n + 2 and in the light of n + 3 (measured on all three), so each picture is judged by the header before it. Not taken: finding 60 Hz lamps |
| Lights on the back | `Lights/PongAw20036*`, C 2e2665f; `PongLights.c` ours | C `PongAw20036Device.cpp`, which follows the screen's brightness like a glowing logo | taken 29 December, one brightness for all: `kern.pong_glyph` 0..128, off by itself. Seen by the main camera |
| True Tone | sheng PR #377 (open): `ShengAlsHidService.cpp`, `ShengAlsHidCore.h`, two IOHIDEvent functions with their bridge; the matrix is our `PongColour.h` | C has none | taken 31 December. Our sensor's kind is `rgb` (red, green, blue, clear, **kelvin**, clear), not `cct_front`; `pong-sensord` writes `kern.pong_kelvin` before `kern.pong_lux`. Fed 2700, 4000, 5000, 6500, 9000 K the white goes from 1/0.81/0.67 over neutral to 0.89/0.91/1; no change while the light rests |
| The panel's colours | the white: ours, in `PongColour.h`; `IOMFBSupportsICC` = no: OPPO `Opd2515Dpout` | sheng and C publish sRGB for every panel | taken 31 December, `docs/colours.md`. macOS gets the primaries from `phone/display` |
| Charge limit | `Adsp/PongSmc.cpp`, `Adsp/Opd2515SmcProto.h` from OPPO `Opd2515Smc*`; `Hold` in `Adsp/Battery.h` ours, with the switch LineageOS uses for this phone (`scenario_fcc`) | C has none | System Settings > Battery; above the limit the battery is used down to it. No High Power mode |
| Torch | `Lights/PongTorch.c`, ours; registers after Linux' leds-qcom-flash driver | nobody has one | `kern.pong_torch` 0..100 %, at most 500 mA in all as under this phone's Linux; menu in `phone/menu` |
| Random numbers | `Gpu/PongRandom.c`, ours; the two registers of Linux' qcom-rng driver | nobody has one: `/chosen/random-seed` is written when the image is built, so every start of an image begins with the same one | 64 bytes from the chip into `write_random()` before the first interrupt and every half an hour, in place of `prngseedd`; `kern.pong_random` |
| Apple's modules without hardware of ours | `[kernel.prelink]` in `board.toml`: 20 beside UniXNU's 77, for classic Bluetooth keyboards and mice, Magic devices, game controllers, USB serial and network adapters, L2TP, NFS, WebDAV, discs | OPPO (9f465b0): 18 of them, without NFS and discs | **theirs taken**, plus nfs, cd9660 and udf; for nfs seven reviewed sites (`scripts/fileset-26C5035r-nfs-symbols.json`), of use to every 26C5035r board |
| What our disks say they are | `pong_storage_identity` in `Ufs/NativeUfs.cpp`, for the UFS disk and the data disk: internal, UFS | OPPO request 471; U, S and C still say "Virtual Interface" | **theirs taken**, 1 January. XNU took `/` and Safari's cryptex for disk images (`MNTK_VIRTUALDEV`, `MNT_REMOVABLE`), which programs and privacy checks can see. Disk Utility lists them under Internal now. Reading is as fast as before |
| The system volume's name | `Ufs/RootVolumeName.h`: OPPO's change of one directory block in memory, after its check | OPPO `Opd2515RootVolname.h` | **theirs taken**, inside our storage driver |
| Vibration motor | `Lights/PongMotor.c`, ours; registers after Linux' aw86927 driver | nobody has one | `kern.pong_haptic` 1..600 ms, `kern.pong_haptic_strength` 0..100, `kern.pong_haptic_status`. 171 Hz from the chip's memory, without the 9 V booster; the clocks are on only during a write. The microphone hears it 17 dB above silence. Used by the fingerprint tool |

## Taken now

| What | From | How the phone shows that it is right |
|---|---|---|
| USB host, off | C `drivers/PongUsb`, `drivers/PongPower/GeniI2c.*` | "First test" below |
| Time left, cycles, capacity, charger | C `drivers/PongPower/{ShengBattmgr.c,PongBattery.cpp}` | `pmset -g batt` shows a time instead of "(no estimate)"; `ioreg -r -c PongBattery -l` has `CycleCount`, `DesignCapacity` (about 4700), `AppleRawMaxCapacity`, `AdapterDetails` with watts; `sysctl kern.pong_adsp` stays 5 |

Left out of theirs on purpose: writing the input current limit (`USB_SET`, 0x33), "critical" at 2 %, and 5 V on the port as proof of a charger,
which is wrong while the phone itself feeds a stick.

## USB host

### Who switches the 5 V

**The charger firmware on the ADSP, by itself.** Neither their code nor ours switches it, and there is no switch for it on our side.
- Stock kernel: `dwc3_otg_start_host()` (dwc3-msm-core.c) uses no regulator for the 5 V; the stock device tree has none for the port.
- Linux: `ucsi.c` and `ucsi_glink.c` read the direction of the power and set only the data role.
- C reads `power_dir` and hands Apple's stack a limit of 900 mA as a number. `ucsi_request_data_host()` exists there and is never called.
- So the phone feeds whatever asks for it (a resistor in the plug) with or without our switch, as it would today with an adapter in it.

**Not settled:** the maker added a setting to this firmware, `NT_OTG_ENABLE` (USB property 21, qti_battery_charger.c). The stock kernel only
passes it on from `/proc`. If it is off after a start, there may be no 5 V under macOS. Reading it is harmless. Nothing here writes it.

### What happens when a computer is plugged in while host mode is on

- Unplugging the stick ends host mode, the port is a device again before the computer comes. A computer is reported as "computer": device mode.
- A cable between two ports that can both be either: the phone may end up feeding the computer and be told "device". Then it is a host without
  anything to talk to, and after 30 seconds it goes back to device mode by itself. No console during that time.
- A hub with its own power: host, and the 5 V come from outside.

### What is touched, only while host mode is on

| Block | What |
|---|---|
| USB controller 0xa600000 | core reset, role bit, then Apple's driver |
| eUSB2 PHY 0x88e3000 | its start sequence |
| GCC | reset of the PHY (0x22000); votes of the I2C block (0x62008) only if missing; power domain and clocks are read, not written |
| I2C 0x994000 | repeater 0x4f: registers 6, 7, 8 as on Linux |
| Pads | GPIO 206 and 207 only; no other page is mapped (28 to 31 belong to TrustZone) |
| PMIC | PM8350C GPIO 7, one pulse: the repeater's reset. No charger limit, no reset setting, no rail |
| SMMU | our own slot 0 and bank 73, checked before the first write |

Weak point: on our image no transaction with the repeater has ever succeeded; an earlier probe stopped at its own checks. If it cannot be reached, the
status says "PHY clocks or repeater" and device mode was not touched; if only its restart fails, "repeater", and device mode comes back.

### Ways back without a cable

Unplug; `sysctl kern.pong_usb_host=0` over Wi-Fi or in Terminal; the time limit; 30 seconds without a device; a restart.

### First test

1. An image with `pong_usb_host=1` and `pong-active=1`: in `kernel_args` of `board.toml` and in `expected_args` of
   `scripts/verify-pong-root-image.py` (30 bytes; 911 of 1000 are in use).
   Both files as `tools/pong-loop get desk45d` gives them, not from here: the build prepares them. Ready: `usbhost4-1229193659` (29 December, 19:37,
   = works-2026-12-29i; build it anew from the newest tag before the test, 35 s; with the other port's sturdier repeater start).
2. First `pong-active=1` alone, without anything of USB: `pmset -a disablesleep 1`, then `docs/upstream-kernel.md`. It wakes power management of
   all of I/O Kit. (Done; since 30 December the phone also comes back from a sleep of the whole system, see there.)
3. Wi-Fi ssh open, Mac cable in, switch at 0: `sysctl kern.pong_usb_host_status` must say `port=device connector=computer 5V=from-outside`.
   Cable out: `connector=nothing`. The charger firmware must have been started (`kern.pong_adsp` 5).
4. Switch still 0, an adapter with a stick in it: `connector=device 5V=from-the-phone`, and the stick's light. **If not, stop**: then
   `NT_OTG_ENABLE` is the first thing to read, before anything is written.
5. `sysctl kern.pong_usb_host=60`. Within some seconds `port=host opmode=...`, `portsc` not 0, `fsr=0x0`; `ioreg -p IOUSB -l` lists the stick.
6. After 60 seconds, or `=0`: `port=device`. Mac cable in: console and internet must be back. Only then `=1`, a keyboard, a hub.

### After the first test (2026-12-29, a hub with its own power)

Host mode, the hub, a second hub in it and one device came up; two ports never did, and most first requests to devices behind the hub ended in
"transaction error" (0xe00002ed). UniXNU lists the same as open. Found by comparing with `dwc3-msm-core.c` of Nothing's kernel: from core 1.70a on it
sets `GUCTL3.USB20_RETRY_DISABLE` together with the packet gap (STAR 9001346572: an endpoint that answers NAK all the time, as a hub's status endpoint
does, keeps new endpoints out of the controller's cache). C clears that bit, UniXNU leaves it off. Ours is on now: **not tried with a hub yet**.
`kern.pong_usb_host_quirks` changes the settings from the next switch to host on, so one session can compare: 14 (as before), 30 (new default),
1054 (30 and no line check between packets), 94 (30 and the frame length for 19.2 MHz). PHY start sequence and tuning are the same as the stock kernel's.

Stop if the phone gets warm at the port, `fsr` is not 0 or the console does not come back; a restart brings device mode in every case.

## Closed points of the earlier comparison

- **Ath12kWifi #31** (work cancelled after a firmware crash): not needed. Our failure hook ends the driver's work first and restarts it (`Restart.h`).
- **#12** (scan without a name): not needed, ours always sends one empty name. It would be the way to the new station code on this chip; joining is not
  tested there.
- **#14** (single packets, hotspots): concerns the new code. Ours hands on every frame at once. Its lifting of "no sending" on channels is not taken: that is a
  rule of the radio authorities.
- **#24** (802.1X, networks with a user name): missing in ours, needs the new station code, still open there.
- **#28** (scan cache for location): needs the new code.
- **QcaBluetooth #12** (LE keyboards that stall): the queue is not needed. The other half answers in the controller's place: macOS waits for two events
  after "features" that this chip never sends. No LE keyboard was ever connected here. Take it if `kern.pong_bt_trace` shows 3e04 without 3e07 and
  3e0c and the keyboard hangs.
- **QcomCamera #1** (colours): BT.709 and ten bits are already in ours. Its brightening, contrast and 1.5 times colour are taste, on another sensor.
- **QcomIris #4 to #7**: AV1, encoder and sessions after a pause do not concern our decoder.

## Open decisions

- `NT_OTG_ENABLE`: only if step 4 shows no 5 V.
- `pong-active=1`: needed for host mode, changes much more than USB.
- Licences: `PongHostPhy.h` and `PongHostRole.h` are GPL-2.0-only in part, as the decoder's files already are (`NOTICE.md`).
