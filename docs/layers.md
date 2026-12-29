# Separate hardware layers for windows, video and the pointer

State 2026-12-29. Question: UniXNU-sheng lets its display controller (DPU 9.0) put several layers together. Should ours (DPU 8.1) do it too?

**Decision: no, not now, and nothing was built.** On our phone macOS gives the display only one thing as a layer of its own: the mouse pointer.
Windows and video stay in the desktop picture, whatever the display could do. The phone is used by touch, so the benefit is small. A layer for
video needs a change inside macOS that nobody has tried; first measure what it could save at most (last section).

How sure: *read* = in code, *measured* = on a device, *inferred* = concluded from those.

## What macOS hands over

| What | Own layer? | Why |
|---|---|---|
| Pointer | yes, if we publish `CursorPlane` and more than one layer | *measured* on baldur (macOS 27.3): 128x128 on layer 1, 592 of 592 flips latched, 232 of 240 were the pointer alone |
| Full screen video, video in a window | no | the refusal below, *read* |
| Windows, full screen apps | no | the same. *Measured* on baldur with two layers published: 624 + 368 pictures of a full screen app and 523 + 314 of a borderless window, "neither produced an additional display surface" |

**The refusal.** `IOMFBDisplay::detach_layer` in QuartzCore decides about every layer. Its first question is `CADeviceIsVirtualized`; if yes it
returns reason 0xb and looks at nothing else. Read in macOS 27.0 (branch at +0x7c), and by an earlier helper in our 27.3 (`notes/vmmhide/report.md`).
The answer comes from `kern.hv_vmm_present`, which is 1 here (`vmm-present` in `board.toml`). The pointer goes another way,
`IOMFBDisplay::set_cursor_surface`, which is open to a virtual device.

**Why not just answer 0 to WindowServer?** `kern.pong_vmm_hide` could. The same flag also chooses the picture format (10 bit XR), compressed surfaces, the
backdrop by compute shader, and brightness and mode handling: 55 places in QuartzCore 27.0. Our driver does not do all of that. The report says keep 1.

**Sheng is in the same position** (*inferred*): `vmm-present = 1`, WindowServer is not in its `vmm-hide` list, none of its four text corrections touches
`detach_layer`. So its video layers should see no video from macOS either. A counter on their tablet would settle it.

## What the others measured

- **Sheng:** no gain is written down anywhere: no frame rate, no power, no GPU load. The evidence for four layers is a test on the host; it ends with
  "Four simultaneous layers still need device confirmation" (`porting.toml`, display evidence 39).
  Their history: on (0e33453), off on 25 December because of a black screen with pointer-only pictures (f2e5153), on again on the 28th (c7a7ecc), default
  four to three layers on the 29th without a reason (10ff217). Their README: "The compositor can combine several windows into one surface."
  Searched all device records: no macOS device with a layer for video or a window.
- **Baldur** (DPU 13): the pointer works after three rounds of faults: lock screen black on two starts (R38), flicker and freeze (R160), invisible
  pointer (R162). No power or GPU figure.
- **fuxi-kerfand** (SM8550, a phone panel like ours) needed CTL_FLUSH bit 17 before a second pipe latched beside a video. That phone runs **iOS** 27.0.1. The shared layer
  code is for iOS and iPadOS as well, which do not take themselves for a virtual machine: there video planes make sense (*inferred*).

## What we could gain

| Case | Possible gain |
|---|---|
| Touch only | none as long as nobody moves a pointer (*inferred*, not looked at on the phone) |
| Mouse or trackpad | a pointer move costs no new desktop picture. Its size is not measured; the GPU does short work in about 0.2 ms |
| Desktop at rest | none: graphics sleeps 99 % of the time already |
| Drags, Maps | none: 107-110 pictures a second, limited by the program and WindowServer, and windows stay in layer 0 |
| Film | not reachable today. Upper limit unknown: WindowServer takes 17 % of a core for a 720p film (measured with the older software decoder) |

GPU sleep at rest saved about 60 mW of 1.8 W. That is the size of what "less GPU work" gives here; the larger consumers are elsewhere.

## DPU 8.1 against 9.0

From Linux v6.18 `dpu_8_1_sm8450.h`, `dpu_hw_{sspp,lm,ctl}.c`, `sm8450.dtsi`. Offsets are from MDP (0xae01000).

| | DPU 8.1 (ours) | Meaning for layers |
|---|---|---|
| Pipes | VIG0-3 at 0x4000 + n*0x2000, DMA0-3 at 0x24000 + n*0x2000 | no DMA4/5 as on 9.0. 1080 pixels fit one mixer, so no left/right split as on sheng |
| Scaling, YUV | only VIG (QSEED3 3.1, CSC) | video needs a second VIG, the pointer fits an unscaled DMA. For the desktop itself: `scaling.md` |
| Mixer | LM0 at 0x44000, 11 stages at 0x20 + n*0x18, line up to 5120 | enough. **We never read which mixer and stage the firmware uses;** LM0 is the likely one, and we do not map it |
| Layer bits | CTL_LAYER 0x00, EXT 0x40, EXT2 0x70, EXT3 0xa0; no EXT4 | DMA0: bits 18-20, and bit 16 in EXT |
| Fetch active | CTL 0xfc: VIG n = bit 16+n, DMA n = bit n | `survey()` accepts exactly one VIG bit |
| Flush | VIG0-3 = 0, 1, 2, 18; DMA0-3 = 11, 12, 24, 25; LM0 = 6; CTL = 17 | we flush one pipe bit |
| UBWC | 4.0, as we use it now | same layout; the pointer is linear |
| Memory streams | 0x2800, mask 0x402, for the whole display | our tables serve every pipe. The 8 slots are made for the desktop's surfaces and are never freed while live: a layer needs its own |
| Clock | runs at 500 MHz (*measured*), one full picture at 120 Hz is 313 million pixels a second | enough for a second layer |
| Bandwidth | 1.25 GB/s per full 32 bit layer at 120 Hz, 8 MB/s for a 128x128 pointer. Linux allows 13.6 GB/s | *inferred*: the pointer fits, the uncompressed desktop ran with the firmware's vote. For a second full layer that vote must be known first; we send none |

## Which of our guarantees a second layer touches

| Guarantee today | With a second pipe |
|---|---|
| A picture counts as shown when flush is clear, the source address is ours and the panel took a frame | must hold for every pipe. A pointer-only change must wait too: retiring it early caused sheng's flashes |
| Any foreign flush bit, CTL or pipe stops us (`survey`, `verifyLatch`, `sample`, `pathStill`) | each check has to know the second pipe, or it stops the display. Loosening them is the main risk |
| LTPO: rate changes only with no frame on the link | pointer moves are frames: they keep the panel at 120 Hz |
| Idle: our correction of `activate_replay` ends the refresh timers | relies on "no driver of a hardware pointer". With `CursorPlane` it has to be checked again, else timers may run at rest |
| Panel sleep and stop: back to the firmware's picture | first take the second pipe out of the mixer and latch that |
| Screenshot (`snapshot`) and copy path (`mirror`) | show one surface. The pointer would be missing, unless put in by software |
| Rotation, zoom 2 | the pointer's place and size need the same transform; DMA pipes do not scale |
| One layer published: a pointer-only request is refused | the front end must keep each layer's last state, as sheng's does |

## The two ways

| | Move to sheng's front end | Extend ours |
|---|---|---|
| Work | 18 commits, 7,700 new lines with tests, plus our own ABI v2 backend (theirs: 3,200 lines). Port our clock, early flips, LTPO, scaling and snapshots again (`PongVsync.patch` 534 lines, `PongScale.patch`, `PongSnap.patch`, `PongVsync.inc`, `PongLtpo.h`) | multi-layer state in the front end (their approach as the model), a second pipe in `PongDpu.h`, eight guarantees above |
| Risk | high: replaces everything that gives 110 fps and 1-120 Hz today, for a path that carries only the pointer | medium: black screen or a stopped display; switchable, with one layer as the way back |
| Gives | the same: a pointer layer | the same |

**Recommendation:** neither now. If the pointer matters one day (keyboard case, trackpad, external use), extend ours. Do not move to their front end for layers. Its other fixes
can be taken one at a time: keep watching 3d84569 (wait for the latch before retiring any commit) and 439baa2.

## If the pointer gets built

Switch `kern.pong_layers`, 0 by default. The properties `MaxNumLayers`/`CursorPlane` are read when WindowServer starts, so a boot argument has to publish them.
Pipe DMA0, unscaled linear BGRA up to 128x128, one stage above the desktop. Anything else goes back to one layer.
First step, read only and inside blocks we map: CTL0's LAYER words, to learn the mixer and the stage of the desktop. All registers are named in Linux v6.18:

- `dpu_hw_sspp.c`, DMA0 0x24000: SRC_SIZE 0x00, SRC_XY 0x08, OUT_SIZE 0x0c, OUT_XY 0x10, SRC0_ADDR 0x14, YSTRIDE0 0x24, SRC_FORMAT 0x30, UNPACK 0x34,
  OP_MODE 0x38, FETCH_CONFIG 0x48, DANGER/SAFE_LUT 0x60/0x64, QOS_CTRL 0x6c, CREQ_LUT 0x74/0x78, UBWC_ERROR 0x138 (read)
- `dpu_hw_lm.c`, LM0 0x44000: OP_MODE 0x00, and per stage BLEND_OP +0x00 and CONST_ALPHA +0x04. This needs a new map of LM0 alone (length 0x320). **Never
  map or read across the gaps between the blocks:** one read at MDSS + 0x30000 froze the phone.
- `dpu_hw_ctl.c`, CTL0 0x15000: LAYER, LAYER_EXT, FETCH_PIPE_ACTIVE 0xfc, FLUSH 0x18, START 0x1c

## What to do first instead: measure the upper limit for video

No new code. On the phone, 60 s each with `notes/idlepower/power.c`, screen lit, same brightness, twice in turns:

1. Still desktop. Expect about 1.8 W.
2. A 1080p60 film full screen in QuickTime. Note power, WindowServer's CPU share, GPU jobs per second.
3. The same film decoded with `vtplay -r 60` and not shown. It also checks every picture on the processor, which a player does not: note its CPU share.

(2) minus (1) is certainly more than a video layer can save: decoding and QuickTime's own work are in it. (2) minus (3) is the closer estimate, too low by the cost of the check in (3).
If even the first is small (my threshold: 100 mW), close the subject. If the second is clearly above that, the next step is one text correction of the refusal in `detach_layer`,
in an image of its own, only to count what macOS then offers (layer, format, size) while our driver still refuses it. Only with those counts is a second VIG pipe worth designing.
