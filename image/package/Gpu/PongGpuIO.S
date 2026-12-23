// SPDX-License-Identifier: BSD-2-Clause-Patent
// x0 is the address, x1 the source word or destination pointer.
// Only each labeled instruction can take the +8 synchronous fault return.
.text
.p2align 2
.globl _pong_gpu_ld32
_pong_gpu_ld32:
    bti c
.globl _pong_gpu_ldr32_insn
_pong_gpu_ldr32_insn:
    ldr w2, [x0]
    b 1f
    mov w0, #1
    ret
1:  str w2, [x1]
    mov w0, #0
    ret
.globl _pong_gpu_ld64
_pong_gpu_ld64:
    bti c
.globl _pong_gpu_ldr64_insn
_pong_gpu_ldr64_insn:
    ldr x2, [x0]
    b 1f
    mov w0, #1
    ret
1:  str x2, [x1]
    mov w0, #0
    ret
.globl _pong_gpu_st32
_pong_gpu_st32:
    bti c
    dsb sy
.globl _pong_gpu_str32_insn
_pong_gpu_str32_insn:
    str w1, [x0]
    b 1f
    mov w0, #1
    ret
1:  dsb sy
    mov w0, #0
    ret
.globl _pong_gpu_st64
_pong_gpu_st64:
    bti c
    dsb sy
.globl _pong_gpu_str64_insn
_pong_gpu_str64_insn:
    str x1, [x0]
    b 1f
    mov w0, #1
    ret
1:  dsb sy
    mov w0, #0
    ret
.globl _pong_gpu_st8
_pong_gpu_st8:
    bti c
.globl _pong_gpu_str8_insn
_pong_gpu_str8_insn:
    strb w1, [x0]
    b 1f
    mov w0, #1
    ret
1:  mov w0, #0
    ret
