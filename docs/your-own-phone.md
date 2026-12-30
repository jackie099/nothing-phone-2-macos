# What belongs to one phone

These places had the values of our phone. They are empty, off or locked here.

Do not write yours into these files, or they end up in your next commit. Put them into `mine/values.patch`: `mine.py` lays it over a copy of `image/`
before each build, and git ignores the folder. To make it, change a copy of the files and compare: `diff -ru a/image b/image`. The camera tables and
`driver.path` (which graphics driver goes into the image) are files of their own that git ignores too.

| Place | What | How to get yours |
|---|---|---|
| `image/package/Ufs/PmosGate.h` | block numbers of the partition for macOS and of its data part; size of the flash | `sgdisk -p` on `/dev/block/sda` (4096-byte blocks). The data part starts 24 GiB after the partition's first block and ends with its last complete 128 MiB. `end` is the last block plus one. The `static_assert`s below have our sizes in them, so they stop you until you have worked out yours as well, but **nobody checks that the partition is yours** |
| `image/package/Ufs/PmosData.h` | three identifiers: one of your own choice for the marker block, the APFS container and its data volume | `uuidgen`; `diskutil apfs list` for the image you make. The kernel writes only behind a marker block with all three |
| `image/board.toml`, `[userdata]` | the same partition for UniXNU's tools. Its name is UniXNU's word for the place of macOS, **not** Android's `userdata` | as above |
| `build/45d3308/unixnu.patch` | makes UniXNU's image builder refuse every other partition than ours, and takes out its hint to flash `userdata` | put your numbers there too |
| `image/scripts/verify-pong-root-image.py` | the same identifiers and digests of our files | the check of a finished image; it fails for everybody else until they are replaced |
| `image/package/Usb/PongUsb.cpp`, `PONG_RTC_EPOCH` | offset of the phone's clock. 0: not measured | the line `pong-rtc: network time` in the kernel's log prints it |
| `image/package/Gpu/PongCamera{Sensor,Front,Main}.h`, `phone/camera/tables.h` | camera tables | `phone/camera/make_tables.py` |

When the first two are right, define `PONG_LAYOUT_IS_MINE` in `PmosGate.h`. Without it nothing that touches the storage compiles.

## Debugging over USB

Off here, because it gives a root shell, touch input and register access to anybody with a cable. For a phone on your desk, in `kernel_args` of
`image/board.toml` and in `expected_args` of the check (and in its three lines that say they are off): `pong-usb=2 pong-run=1`, and `pong-dbg=1 pong-inject=1` for registers and touch.
We have always run it with them; a start without them is not tried.
