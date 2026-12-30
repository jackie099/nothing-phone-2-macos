# macOS on the Nothing Phone (2): the source

Everything the phone's macOS image and graphics driver are built from, in one place and under version control. This repository is local and is never pushed:
`image/` contains code that is private to our port. Notes and experiments stay in `../notes`; nothing from there is built into an image any more.

| Path | What |
|---|---|
| `image/` | The whole board as it is on the build host. A path here is the path there; `image/xnu/PATH` replaces a kernel source of Apple's XNU |
| `image/package/Ufs/` | The storage driver. Only goes into an image through the complete chain of `build.py` |
| `build.py` | Full image: `./build.py > log/NAME.log` (about 6 minutes, ends with `CHAIN: OK`) |
| `build/` | Its scripts for the build host, and `base.sha256`: the board that the build host starts from (track base45d) |
| `build/45d3308/` | How that starting point was made from UniXNU 45d3308, and our changes to UniXNU's own scripts (`docs/upstream-kernel.md`) |
| `check.py` | Is a clean-up only a clean-up? Compares all compiled files with the last full image |
| `driver/` | The Metal driver (NativeMetal V2), a repository of its own because it follows the public project. Branch `next` is ours: what the phone runs |
| `mesa/pong.patch` | Our changes to Mesa 85fda3b, whose shader compiler is in the driver |
| `build-driver.sh` | Builds `driver/` for the phone (80 s) |
| `driver.path` | The built driver that goes into the next image |
| `phone/` | Scripts and plug-ins that are installed on the phone itself |
| `tests/` | Host tests: `tests/run.sh` (about 8 minutes on a quiet Mac). No phone needed |
| `docs/` | How the larger parts work: [layers](docs/layers.md) and [scaling](docs/scaling.md) of the desktop, [system sleep](docs/sleep.md), and what comes from UniXNU ([kernel](docs/upstream-kernel.md), [parts](docs/upstream-parts.md)) |

## Rules
- Only code that ran on the phone goes to `main`. A tag `works-DATE` marks a state whose image was booted and checked.
- New work: a git worktree or branch here, not another copy of the tree. For a quick image: `tools/pong-loop desk45d package/X=port/image/package/X --no-boot`.
- A change that should not change behaviour has to pass `check.py --lines` (`0 not`, nothing marked NOT). Anything else needs the phone before it gets a tag.
- A whole kernel file in `image/xnu` undoes what a newer UniXNU changes in it. `build/xnu.sha256` has the file that each was made from, and the build refuses
  another one. For a small change take a part in a patch instead (`pong-root.patch`).
- A kernel source that is in `image/xnu` is edited only there: the parts of `pong-reset.patch` for these files are not used, and have to stay as they are.
  The build also refuses any change to `patches/xnu-12377/series`.
- Switches (`kern.pong_*`) are used by the scripts in `phone/`, which are installed on the phone by hand: do not rename them.
