# macOS on the Nothing Phone (2): the source

Everything the phone's macOS image and graphics driver are built from, in one place and under version control. This repository is local and is never pushed:
`image/` contains code that is private to our port. Notes and experiments stay in `../notes`; nothing from there is built into an image any more.

| Path | What |
|---|---|
| `image/` | The whole board as it is on the build host. A path here is the path there; `image/xnu/PATH` replaces a kernel source of Apple's XNU |
| `image/package/Ufs/` | The storage driver. Only goes into an image through the complete chain of `build.py` |
| `build.py` | Full image: `./build.py > log/NAME.log` (about 6 minutes, ends with `CHAIN: OK`) |
| `build/` | Its scripts for the build host, and `base.sha256`: the board that the build host starts from (track merge7p) |
| `build/45d3308/` | The same image on a newer UniXNU: `./build.py --upstream 45d3308`, see `docs/upstream-kernel.md` |
| `check.py` | Is a clean-up only a clean-up? Compares all compiled files with the last full image |
| `driver/` | The Metal driver (NativeMetal V2), a repository of its own because it follows the public project. Branch `pong` is ours |
| `mesa/pong.patch` | Our changes to Mesa 85fda3b, whose shader compiler is in the driver |
| `build-driver.sh` | Builds `driver/` for the phone (80 s) |
| `driver.path` | The built driver that goes into the next image |
| `phone/` | Scripts and plug-ins that are installed on the phone itself |
| `tests/` | Host tests: `tests/run.sh`. No phone needed |

## Rules
- Only code that ran on the phone goes to `main`. A tag `works-DATE` marks a state whose image was booted and checked.
- New work: a git worktree or branch here, not another copy of the tree. For a quick image: `tools/pong-loop merge8p package/X=port/image/package/X --no-boot`.
- A change that should not change behaviour has to pass `check.py --lines` (`0 not`, nothing marked NOT). Anything else needs the phone before it gets a tag.
- A change in `image/` must still fit `build/45d3308/image.patch` (`tests/run.sh system` says so) as long as both UniXNUs are built.
- A kernel source that is in `image/xnu` is edited only there: the parts of `pong-reset.patch` for these files are not used, and have to stay as they are.
  The build also refuses any change to `patches/xnu-12377/series`.
- Switches (`kern.pong_*`) are used by scripts on the phone (`../notes/desktop-up`): do not rename them.
