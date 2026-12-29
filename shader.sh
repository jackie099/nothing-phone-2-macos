#!/bin/zsh
# shader.sh FILE.metal FUNCTION [safe]: machine code for the A730 of one function, compiled here on the Mac (./compiler-tools.sh first).
# ENV=... e.g. IR3_SHADER_DEBUG=nir,disasm prints Mesa's steps.
cd ${0:A:h} || exit 1; t=$(mktemp -d); trap 'rm -rf $t' EXIT
[ -x .work/mklib ] || xcrun clang -fobjc-arc -w -framework Metal -framework Foundation ../notes/metal-suite/types/mklib.m -o .work/mklib
.work/mklib ${1:A} $t/a.metallib $3 || exit 1; .work/cc1 $t/a.metallib $2 0x323 "" $t/a.bin || exit 1
xxd -e -g4 -c8 $t/a.bin | awk '{print $2 $3}' > $t/w; ../notes/scroll/ir3dis < $t/w 2>&1 | head ${N:--200}
