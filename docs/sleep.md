# System sleep

Closing the lid of a Mac, for a phone without a lid: macOS stops all programs, the processor and nearly everything around it lose their power, and the power key or a planned
wake-up brings all of it back. Code: `image/package/Sleep`, `image/package/Smp/ArmCpu.patch`, `phone/pong-desktop-up.sh`; tests: `tests/power/sleep`, `tests/power/wifi`,
`tests/gpu/park`, `tests/display/cold`. What it is modelled on (UniXNU-sheng, the OPPO port, Linux, Nothing's kernel) stands at the top of each file.

Not to be confused with a dark screen: there macOS goes on working (music, downloads), only the panel, the GPU, the flash link and the radio rest.

## Who decides
macOS. `pmset disablesleep 1` forbids it, and that is how the phone starts (`pong-desktop-up.sh`) until a real press of the power key has ended a sleep once. Without
`kern.pong_sleep=1` there is no wake source and the driver refuses.

## Down
`goDown()` in `PongSleep.cpp`, with the kernel still running:
1. The next wake-up macOS has planned becomes the alarm; `kern.pong_sleep_longest` may shorten it.
2. Wi-Fi says goodbye to the access point, then Wi-Fi and Bluetooth lose their power. A sleep of 15 minutes killed the chip's firmware, so it always starts anew.
3. The GPU goes off (`pong_gpu_park`), once its last work is done.
4. The panel is asleep already; the display controller's 53 register blocks are stored and it goes off (`PongDispCold.cpp`).
5. The USB port rests.

`suspendTick()`, on the last core with interrupts masked:

6. The clock in the power chip gets the alarm: the core's own timer has no power in a deep sleep.
7. The flash controller hibernates its link and stops its clocks (`PongUfsPark.cpp`).
8. `whoIsBusy()` asks everybody else who uses memory: radio, USB, audio and sensor processor, video decoder, cameras, flash. `pong_sleep_may()` turns that into what may be given up.
   Rails go all or none, because the display's rail stands on the main one.
9. The requests for a sleep and for the time after it are written into the power controller's own slots (`PongSleepVotes.c`). It applies them only when all cores are off and we asked for the state
   ourselves (`kern.pong_sleep_osi=1`, state `0x4100c344`).
10. The hypervisor's watchdog stops: nobody can feed it.

If one step refuses, the sleep still happens, only less deep.

## Up
The key and the clock use the same line (PMIC arbiter, SPI 481). `resumeTick()` starts the watchdog and the flash again, `comeUp()` the rest: GPU (on its own thread), display, USB, radio. The network is
back about 5 s later. After a wake for housekeeping the screen stays dark and macOS goes back to sleep by itself after about 20 s.

A sleep may be called off at the last moment; `goDown()` and `comeUp()` therefore run once each, whatever messages come.

## Looking at it
| `kern.pong_...` | |
|---|---|
| `sleep_stats` | Sleeps, what ended them, `votes 17` = everything given up, `at work` = who kept it from that (hex: 1 Wi-Fi, 2 USB, 4 audio, 8 sensors, 10 video, 20 camera, 40 flash) |
| `soc_sleep` | How long the main rail (`cxsd`) and the memory (`ddr`) were off. Running totals since the start: take the difference |
| `dsp_sleep` | `processor times` grows by one for every sleep in which our requests really went |
| `dispcold` | The display's switch-off: rebuilds, refusals, and which words came back different |

On the phone (`notes/deepsleep`): `real.sh SECONDS TIMES` single sleeps, `natural.sh MINUTES` as macOS does it, `dark.sh LONGEST MINUTES` many in a row, `drain.sh SECONDS` consumption from the battery with the cable in.
Each sleep locks the session.

## Never
- Switch off the GPU clocks `0x913c`, `0x93e8` or `0x9148`: the next look at the GPU's clock block never ends.
- Look at GPIO 28 to 31, for whatever reason (TrustZone's; the phone resets at once).
- Try something new in a deep sleep without a second, proven way to wake up. A phone that stays asleep needs a hand on its key.
