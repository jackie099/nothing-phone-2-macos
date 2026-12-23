#!/usr/bin/env python3
"""[firmware] preflight: check the inputs and apply firmware/uefi-pong-unixnu-ram.patch to the uefi-pong checkout.

Runs from the generated tree (cwd; its package/ links to UniXNU's) with UNIXNU_UEFI and UNIXNU_DEVICE set. Fails
closed unless:
- uefi-pong is at 997ae23d, the revision the patch and the 2026-12-19 RAM boot used;
- every UniXNU file that firmware/unixnu-ramdisk-mailbox-address.patch and firmware/unixnu-ramdisk-brotli.patch
  touch is exactly UniXNU HEAD plus those two patches, in that order (otherwise pong's BootShim and the driver could
  use different mailboxes, or the packer and the driver different chunk frames);
- after applying, every file the patch touches is exactly HEAD plus the patch, the only other tracked change is
  build_uefi.py (the 2026-12-19 AsmMacroLib fix to uefi-pong's own build script, which UniXNU does not run), and
  the submodules the build uses sit at their recorded commits with no tracked changes.
The patch stays applied (UniXNU does not revert preflight changes): `git -C <uefi-pong> apply -R <patch>` undoes it.
Idempotent. See firmware/README.md.
"""
import os
from pathlib import Path
import subprocess
import tempfile

UEFI_REVISION = '997ae23d4ef578a4c0529fa52dc51aa0eb7789aa'
SUBMODULES = ['Binaries', 'Common/Mu', 'Common/Mu_OEM_Sample', 'Silicium-ACPI',
              'Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl']  # board.toml [firmware] submodules
DRIVER = 'package/UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.c'
device = Path(os.environ.get('UNIXNU_DEVICE') or Path(__file__).resolve().parents[1])
uefi = Path(os.environ['UNIXNU_UEFI'])
patch = device / 'firmware/uefi-pong-unixnu-ram.patch'
unixnu_patch = device / 'firmware/unixnu-ramdisk-mailbox-address.patch'
brotli_patch = device / 'firmware/unixnu-ramdisk-brotli.patch'   # Brotli chunk frames: driver, packer, host test
unixnu = Path('package').resolve().parent


def git(repo, *args, check=True, text=True):
    result = subprocess.run(['git', '-C', str(repo), *args], capture_output=True, text=text)
    if check and result.returncode:
        raise SystemExit(f'git {" ".join(args)} failed in {repo}:\n{result.stderr}')
    return result


def touched(diff):
    return [line[len('+++ b/'):] for line in diff.read_text().splitlines() if line.startswith('+++ b/')]


def created(diff):
    """Files the diff adds (no HEAD version)."""
    names, current = set(), None
    for line in diff.read_text().splitlines():
        if line.startswith('diff --git a/'):
            current = line.split(' b/', 1)[1]
        elif line.startswith('new file mode') and current:
            names.add(current)
    return names


def expected(repo, *diffs):
    """Each file the diffs touch, as HEAD plus the diffs applied in order (bytes); a file a diff adds starts empty."""
    new = set().union(*(created(diff) for diff in diffs))
    names = list(dict.fromkeys(name for diff in diffs for name in touched(diff)))
    with tempfile.TemporaryDirectory() as scratch:
        for name in names:
            if name in new:
                continue
            target = Path(scratch) / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(git(repo, 'show', f'HEAD:{name}', text=False).stdout)
        for diff in diffs:
            result = subprocess.run(['git', 'apply', str(diff)], cwd=scratch, capture_output=True, text=True)
            if result.returncode:
                raise SystemExit(f'{diff.name} does not apply to HEAD of {repo} (plus the patches before it):\n{result.stderr}')
        return {name: (Path(scratch) / name).read_bytes() for name in names}


for path in (patch, unixnu_patch, brotli_patch):
    if not path.is_file():
        raise SystemExit(f'{path} missing')
head = git(uefi, 'rev-parse', 'HEAD').stdout.strip()
if head != UEFI_REVISION:
    raise SystemExit(f'uefi-pong is at {head}, expected {UEFI_REVISION}')
unixnu_files = expected(unixnu, unixnu_patch, brotli_patch)
BROTLI_REQUIRED = {DRIVER, 'package/UniXNUPkg/Driver/UniXNURamDiskDxe/BrotliChunk.c',
                   'package/UniXNUPkg/Driver/UniXNURamDiskDxe/BrotliChunk.h',
                   'package/UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf', 'scripts/unixnu/ramdisk.py'}
if DRIVER not in touched(unixnu_patch) or not BROTLI_REQUIRED <= set(touched(brotli_patch)):
    raise SystemExit(f'{unixnu_patch.name} must touch {DRIVER}; {brotli_patch.name} must touch {sorted(BROTLI_REQUIRED)}')
for name, content in unixnu_files.items():
    if not (unixnu / name).is_file() or (unixnu / name).read_bytes() != content:
        raise SystemExit(f'{unixnu / name} is not UniXNU HEAD plus {unixnu_patch.name} and {brotli_patch.name}: '
                         'apply those patches to UniXNU')

if git(uefi, 'apply', '--check', '--reverse', str(patch), check=False).returncode == 0:
    print(f'{patch.name}: already applied to {uefi}')
else:
    check = git(uefi, 'apply', '--check', str(patch), check=False)
    if check.returncode:
        raise SystemExit(f'{patch.name} does not apply to {uefi} (another version applied? undo it with git apply -R):\n{check.stderr}')
    git(uefi, 'apply', str(patch))
    print(f'{patch.name}: applied to {uefi}')

for name, content in expected(uefi, patch).items():
    if (uefi / name).read_bytes() != content:
        raise SystemExit(f'{uefi / name} differs from uefi-pong HEAD plus {patch.name}')
changed = {line[3:] for line in git(uefi, 'status', '--porcelain', '--ignore-submodules=all', '--untracked-files=no').stdout.splitlines()}
unexpected = sorted(changed - set(touched(patch)) - {'build_uefi.py'})
if unexpected:
    raise SystemExit(f'unexpected changes in {uefi}: {", ".join(unexpected)}')
for sub in SUBMODULES:
    state = git(uefi, 'submodule', 'status', '--', sub).stdout
    if not state.startswith(' ') or git(uefi / sub, 'status', '--porcelain', '--untracked-files=no').stdout:
        raise SystemExit(f'submodule {sub} is not clean at its recorded commit: {state.strip()}')
print(f'uefi-pong {UEFI_REVISION[:8]}: patched files exact ({len(touched(patch))}), other tracked change build_uefi.py only, '
      f'{len(SUBMODULES)} submodules clean; UniXNU files ({len(unixnu_files)}) = HEAD + {unixnu_patch.name} + {brotli_patch.name}')
