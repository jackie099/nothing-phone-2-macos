# Larger desktops through the display controller's scaler

State 2026-12-29: works on the phone in all three sizes, window drags at 106 to 111 fps, no faults. The picture on the panel has not been judged by eye yet.

System Settings > Displays offers 640x1429, 672x1501 and 800x1787 points. macOS then draws one surface of twice that size and leaves the display at 1080x2412.
The pipe (VIG0, QSEED3 3.1) reads that surface and shrinks it. Before, the processor did it for every picture: nearest neighbour, 69 fps in a window drag instead of 110.
`PongDpu.h` drives it, `PongDpuPlan.h` has the words and the limits. Smaller desktops than the panel are still copied, and so is everything in the enlarged raster (zoom 2).

## The three sizes

| Surface | Memory, linear | Clock needed | Bandwidth, linear | Step x, y |
|---|---|---|---|---|
| 1080x2412 | 10.0 MiB | 333 MHz | 1.5 GB/s | the firmware's words |
| 1280x2858 | 14.0 MiB | 395 MHz | 2.1 GB/s | 0x25ed09, 0x25eac5 |
| 1344x3002 | 15.4 MiB | 415 MHz | 2.4 GB/s | 0x27d27d, 0x27d3d8 |
| 1600x3574 | 21.8 MiB | 494 MHz | 3.3 GB/s | 0x2f684b, 0x2f6a8f |

- Clock: Linux `_dpu_plane_calc_clk`, 1080 * 2450 lines * 120 Hz * height / 2412, and 5 % more. Bandwidth: `_dpu_plane_calc_bw` with 20 % more, but with the exact ratio of the
  heights, where Linux rounds it down to 1.
- The survey reads what the clock really runs at: CMD and CFG of its root clock (0x0af080ec, 0x0af080f0), and L and the fraction of DISP_CC_PLL0 (0x0af00010, 0x0af00014).
  A size that needs more is refused. An unknown rate (`mdpRunsAt`) refuses all of them. Nothing is written there. The largest size has 1.2 % to spare at 500 MHz.
- Until the first survey a larger picture counts as possible, or a phone that starts in such a mode would never climb. Nothing is shown before a survey.
- Bandwidth: the stock kernel allows 4.5 GB/s for a pipe. We send no vote and live on the firmware's. If that is too little, the panel's underrun bit stops the driver.
  With compressed surfaces less is read; how much is not measured.

## A larger picture, step by step

For 1280x2858 (0x0b2a0500) on the panel (0x096c0438), relative to the pipe at MDP + 0x4000:

1. The surface gets a slot in our tables: 24 MiB each since then, 4 guard pages behind the picture. The panel's own raster may still take 12 MiB at most.
2. The scaler: 0x00 size, 0x38 operation, 0x100-0x128 pixel extension 0 with the size as required pixels, 0xa90-0xa9c phase 0, 0xa10/0xa18 step x, 0xa14/0xa1c step y,
   0xa20 preload 0x02040204, 0xa40/0xa44 size, 0xa48 panel, 0xa04 0x80034001 (bilinear; bit 31 reads back as 0).
3. 0x04 (image size) = size. The survey saves it, and it is written only when a larger picture comes or goes.
4. As for every new layout: 0x30, 0x34, 0x38, 0x24 row, 0x28, 0x44, 0x48, 0x138, 0x1c, 0x14 address. Then flush and start, and the usual proof that it latched.
5. All words of 2 and 3 are read back once. Only the size and the operation decide; any other difference is counted (`differ`).

The next picture of that size is an address, flush and start, as at 1:1. Going back writes the firmware's words in the same order.
While no larger picture is or was on screen, the driver writes what it wrote before, word for word; the survey reads five words more.

**Changing the size** is one latch. Slots are never reused while the panel reads through the table, so when all 8 are taken by both sizes the driver goes back to the firmware's
picture once and climbs again (`refills`, about 2 s of copies, not counted as a fault).

**Faults.** An underrun, a failed store or a failed latch with a larger picture restores the firmware's words and turns the scaler off; the processor copies again.
If the picture was compressed, compression is turned off first and the scaler gets another try.

## Compared with others

| | Linux v6.18 | UniXNU-sheng (DPU 9.0) | Ours |
|---|---|---|---|
| Steps | 2^21 * from / to | the same | the same |
| First phase | 0 | centre: (step - 2^21) / 2 + 0x4000 | 0, as Linux for this version |
| Preload | 4, 2 | 7, 3 | 4, 2 |
| Filter | bilinear, no tables for 3.1 | no tables | bilinear, no tables |
| Image size 0x04 | not written | written | written, saved and restored |
| Compressed | nothing extra | 0x7c = 0, bit 24 in 0x44 | nothing extra: no reason found in their code or in Linux |

The coefficient memory stays untouched. It cannot be read back, so nobody can prove what the firmware left in it.

## Switches

- `kern.pong_dpu_scale`: 1 (default), 0 leaves larger pictures to the processor. The driver sets 0 itself after a fault; writing 1 allows it again.
- `kern.pong_dpu_scale_stats`: `now` 1 while a larger picture is on screen, `src` the last size, `flips`, `resizes`, `refills`, `faults`, the clock with its raw words
  (`mdpMHz=0`: unknown or not read yet), what the last size needs, and `differ` with the first word that read back differently.

## Open

- Screenshots of a compressed larger picture: `kern.pong_fbsnap` answers "scaled". `tools/pong-screen` needs a packet with the size in it and an unpacker for that size.
  Until then set `hw.unixnu_dpu_ubwc_scanout` to 1 for the shot. A linear one is shrunk by the processor with the same filter.
- Leaving a compressed larger picture for the copied path shows black until macOS draws again, as at 1:1.
