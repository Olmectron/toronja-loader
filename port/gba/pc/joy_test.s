@ a program a GameCube sends: gives back each word it gets, plus one, with its buttons above; and shows a colour
    .arm
    .org 0
    b start                 @ 0x000
    .org 0xc0
    b start                 @ multiboot entry
    .org 0xc4
    .word 0
    .org 0xe0
    b start                 @ joybus entry
start:
    mov r0, #0x04000000
    ldr r1, =0xc000         @ RCNT: JOY BUS
    ldr r2, =0x134
    strh r1, [r0, r2]
    mov r3, #0x140
    mov r1, #7
    strh r1, [r0, r3]
    ldr r1, =0x0403
    strh r1, [r0]           @ mode 3
loop:
    ldrh r4, [r0, r3]       @ JOYCNT
    tst r4, #2
    beq loop
    mov r1, #2
    strh r1, [r0, r3]
    ldr r5, [r0, #0x150]    @ received
    add r5, r5, #1
    mov r5, r5, lsl #16
    mov r5, r5, lsr #16
    mov r6, #0x130
    ldrh r6, [r0, r6]       @ KEYINPUT
    ldr r7, =0x3ff
    eor r6, r6, r7
    orr r5, r5, r6, lsl #16
    str r5, [r0, #0x154]
    mov r8, #0x06000000
    strh r5, [r8, #0x50]
    b loop
    .ltorg
    .org 0x1400
    .word 0
