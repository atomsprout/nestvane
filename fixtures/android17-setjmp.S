// setjmp and longjmp for programs that Android was not built with, such as Termux's (libnestvane-setjmp.so).
//
// Nestvane's Android keeps x25-x28 for the host runtime, so its C library's setjmp neither saves nor
// restores them (experiments/aosp/patch.py). A program built elsewhere keeps values of its own there,
// and after its longjmp they were whatever the code in between left: Termux's bash returned from a
// function nested in another with x27 cleared, and crashed. The kernel layer preloads this library into
// every program that has no translation (ProbeLinux::execProcess), and these definitions come before
// the C library's. jmp_buf is the C library's size (32 words); the layout is this file's own:
//   [0] whether the signal mask was saved, [1] the mask, [2-13] x19-x30, [14] sp, [15-22] d8-d15.

    .text
    .p2align 2

    .globl setjmp
    .type setjmp, %function
setjmp:
    mov w1, #1
    b sigsetjmp
    .size setjmp, . - setjmp

    .globl _setjmp
    .type _setjmp, %function
_setjmp:
    mov w1, #0
    b sigsetjmp
    .size _setjmp, . - _setjmp

    .globl sigsetjmp
    .type sigsetjmp, %function
sigsetjmp:
    str x1, [x0]
    stp x19, x20, [x0, #16]
    stp x21, x22, [x0, #32]
    stp x23, x24, [x0, #48]
    stp x25, x26, [x0, #64]
    stp x27, x28, [x0, #80]
    stp x29, x30, [x0, #96]
    mov x2, sp
    str x2, [x0, #112]
    stp d8, d9, [x0, #120]
    stp d10, d11, [x0, #136]
    stp d12, d13, [x0, #152]
    stp d14, d15, [x0, #168]
    cbz w1, 1f
    // rt_sigprocmask(SIG_BLOCK, NULL, &env[1], 8): the mask as it is.
    mov x3, x0
    mov x0, #0
    mov x1, #0
    add x2, x3, #8
    mov x3, #8
    mov x8, #135
    svc #0
1:  mov w0, #0
    ret
    .size sigsetjmp, . - sigsetjmp

    .globl longjmp
    .type longjmp, %function
longjmp:
    b siglongjmp
    .size longjmp, . - longjmp

    .globl _longjmp
    .type _longjmp, %function
_longjmp:
    b siglongjmp
    .size _longjmp, . - _longjmp

    .globl siglongjmp
    .type siglongjmp, %function
siglongjmp:
    mov x19, x0
    mov w20, w1
    ldr x2, [x19]
    cbz x2, 1f
    // rt_sigprocmask(SIG_SETMASK, &env[1], NULL, 8)
    mov x0, #2
    add x1, x19, #8
    mov x2, #0
    mov x3, #8
    mov x8, #135
    svc #0
1:  mov x0, x19
    cmp w20, #0
    csinc w1, w20, wzr, ne
    ldp x19, x20, [x0, #16]
    ldp x21, x22, [x0, #32]
    ldp x23, x24, [x0, #48]
    ldp x25, x26, [x0, #64]
    ldp x27, x28, [x0, #80]
    ldp x29, x30, [x0, #96]
    ldr x2, [x0, #112]
    mov sp, x2
    ldp d8, d9, [x0, #120]
    ldp d10, d11, [x0, #136]
    ldp d12, d13, [x0, #152]
    ldp d14, d15, [x0, #168]
    mov w0, w1
    ret
    .size siglongjmp, . - siglongjmp

    .section .note.GNU-stack, "", %progbits
