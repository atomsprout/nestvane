// Two loops for tools/bench-interpreter.cpp, of the two kinds interpreters are usually quoted for:
// a chain of additions each of which needs the one before, and a mix of the ordinary scalar
// instructions (loads and stores of several sizes, pairs, a multiply, shifts, compares with a select,
// branches of each kind). Both: x0 a zeroed buffer of at least 64 KiB, x1 how many times; they return
// a number that depends on all of it. In the section the benchmark copies.
    .section __TEXT,__bench,regular,pure_instructions
    .globl _interpreter_loop_add
    .p2align 4
_interpreter_loop_add:
    mov x2, #0
1:  add x2, x2, #3
    add x2, x2, #1
    add x2, x2, #4
    add x2, x2, #1
    add x2, x2, #5
    add x2, x2, #9
    add x2, x2, #2
    add x2, x2, #6
    add x2, x2, #5
    add x2, x2, #3
    add x2, x2, #5
    add x2, x2, #8
    add x2, x2, #9
    add x2, x2, #7
    add x2, x2, #9
    add x2, x2, #3
    subs x1, x1, #1
    b.ne 1b
    mov x0, x2
    ret

    .globl _interpreter_loop_mix
    .p2align 4
_interpreter_loop_mix:
    mov w9, #0x79b9
    movk w9, #0x9e37, lsl #16
    mov x10, #0
    mov x11, #1
    mov x12, #0
    mov x13, #0
1:  ldr x2, [x0, x10]
    ldrb w3, [x0, #5]
    ldr w4, [x0, #16]
    ldp x5, x6, [x0, #32]
    eor x11, x11, x1
    mul x11, x11, x9
    eor x11, x11, x11, lsr #27
    and x7, x11, #0x3ff8
    ldr x8, [x0, x7]
    add x12, x12, x8
    add w4, w4, w3
    add x12, x12, x4
    cmp x7, x10
    csel x10, x7, x10, lo
    str x12, [x0, x10]
    tbz x11, #5, 2f
    add x13, x13, #1
    stp x2, x12, [x0, #48]
2:  ldr x14, [x0, #64]
    cmp x14, x2
    b.hi 3f
    sub x12, x12, x14
    str x11, [x0, #64]
3:  lsr x15, x11, #13
    and x15, x15, #0xff
    cbz x0, 4f
    add x12, x12, x15
    add x12, x12, x5, lsl #2
    eor x12, x12, x6
    add x10, x10, #8
    and x10, x10, #0x3ff8
    subs x1, x1, #1
    b.ne 1b
4:  add x0, x12, x13
    ret
