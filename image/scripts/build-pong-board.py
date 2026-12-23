#!/usr/bin/env python3
"""Build libPongBoard.a: the pong board objects linked into the kernel (CONFIG_XNU_EXTRA_LD_ARCHIVES).

Stage 1 holds only kits/pong/PongBoardStubs.c, the inert definitions of board symbols the shared kernel code
refers to. Run by the kernel step from the build tree ([kernel] archives in board.toml).
"""
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from kernel_target import TRIPLE, check_object

OUT = ROOT / 'build/pong-board'
OUT.mkdir(parents=True, exist_ok=True)
SOURCES = [ROOT / 'kits/pong/PongBoardStubs.c']

objects = []
for source in SOURCES:
    destination = OUT / (source.stem + '.o')
    command = ['xcrun', '--sdk', 'iphoneos', 'clang', '-target', TRIPLE, '-mkernel', '-ffreestanding', '-fno-builtin',
               '-fno-stack-check', '-std=gnu11', '-O2', '-mno-implicit-float', '-Wall', '-Wextra', '-Werror',
               '-c', str(source), '-o', str(destination)]
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        raise SystemExit(result.stdout[-4000:])
    check_object(destination.read_bytes(), destination.name)
    objects.append(destination)

archive = OUT / 'libPongBoard.a'
archive.unlink(missing_ok=True)
subprocess.run(['xcrun', 'ar', 'rcs', str(archive), *map(str, objects)], check=True)
symbols = subprocess.check_output(['xcrun', 'nm', '-g', '-j', str(archive)], text=True).split()
print(f'libPongBoard.a: {len(objects)} object(s), {len([s for s in symbols if s.startswith("_")])} global symbols')
