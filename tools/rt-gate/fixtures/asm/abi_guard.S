/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 Pau Aliagas <linuxnow@gmail.com> */
/*
 * abi_guard.S — a function of ours in assembler, in the small: omx_abi_call6 of omx-clap, which calls the function it is
 * handed and counts the calls that came back with a register changed. selftest.sh judges it as it stands (green) and once
 * with each plant below defined, each a body the gate must refuse with the words beside it. guard.c is its caller.
 *
 * plant: PLANT_UNLISTED_NAME `omx_abi_call7` is no ruled assembler function of abi_guard.S
 * plant: PLANT_JUMP_BEFORE_CALL a jump before the call
 * plant: PLANT_REGISTER_REWRITTEN a call that is not through its second argument
 * plant: PLANT_REGISTER_MOVED a call that is not through its second argument
 * plant: PLANT_LOOP a jump back or out of the body
 * plant: PLANT_ATOMIC an instruction it may not hold
 * plant: PLANT_NO_CALL no call
 * plant: PLANT_OTHER_REGISTER a call that is not through its second argument
 * plant: PLANT_CALL_THROUGH_MEMORY a call that is not through its second argument
 * plant: PLANT_TAIL_JUMP an instruction it may not hold
 * plant: PLANT_SECOND_CALL a second call
 * plant: PLANT_CALL_OUTSIDE it refers to `malloc`
 * plant: PLANT_CALL_ITSELF a second call
 * plant: PLANT_SYSTEM_CALL an instruction it may not hold
 * plant: PLANT_NO_RETURN its body does not end in ret
 * plant: PLANT_RETURN_ELSEWHERE a return that names an operand
 * plant: PLANT_SECOND_FUNCTION `omx_abi_call6f` stands apart from the one body
 * plant: PLANT_OTHER_SECTION it holds code outside .text
 */
#ifdef PLANT_UNLISTED_NAME
#define NAME omx_abi_call7
#else
#define NAME omx_abi_call6
#endif
    .text
    .p2align 4
    .globl NAME
#if defined(__x86_64__)
    .type NAME, @function
NAME:
    pushq %rbx
    subq $16, %rsp
    movq %rdi, (%rsp)
#ifdef PLANT_JUMP_BEFORE_CALL
    testq %rdx, %rdx
    je 1f
    movq %rcx, %rsi
1:
#endif
    movq %rsi, %rax
    movq %rdx, %rdi
#ifdef PLANT_REGISTER_REWRITTEN
    movq 8(%rdi), %rax
#endif
#ifdef PLANT_REGISTER_MOVED
    pushq %rdx
    popq %rax
#endif
#ifdef PLANT_LOOP
9:  subq $1, %rcx
    jne 9b
#endif
#ifdef PLANT_ATOMIC
    lock incq (%rsp)
#endif
#if defined(PLANT_NO_CALL)
#elif defined(PLANT_OTHER_REGISTER)
    callq *%rcx
#elif defined(PLANT_CALL_THROUGH_MEMORY)
    callq *(%rax)
#elif defined(PLANT_TAIL_JUMP)
    jmp *%rax
#else
    callq *%rax
#endif
#ifdef PLANT_SECOND_CALL
    callq *%rax
#endif
#ifdef PLANT_CALL_OUTSIDE
    callq malloc
#endif
#ifdef PLANT_CALL_ITSELF
    callq .Lsecond
#endif
#ifdef PLANT_SYSTEM_CALL
    syscall
#endif
    movq (%rsp), %r11
    testq %r11, %r11
    je 2f
    incq (%r11)
2:
    addq $16, %rsp
    popq %rbx
#if defined(PLANT_NO_RETURN)
    nop
#elif defined(PLANT_RETURN_ELSEWHERE)
    retq $8
#else
    retq
#endif
.Lsecond:
#ifdef PLANT_CALL_ITSELF
    retq
#endif
#elif defined(__aarch64__)
    .type NAME, %function
NAME:
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x0, [sp, #16]
#ifdef PLANT_JUMP_BEFORE_CALL
    cbz x2, 1f
    mov x1, x3
1:
#endif
    mov x9, x1
    mov x0, x2
#ifdef PLANT_REGISTER_REWRITTEN
    ldr x9, [x0, #8]
#endif
#ifdef PLANT_REGISTER_MOVED
    str x0, [x9, #8]!
#endif
#ifdef PLANT_LOOP
9:  sub x3, x3, #1
    cbnz x3, 9b
#endif
#ifdef PLANT_ATOMIC
    ldxr x10, [x29]
#endif
#if defined(PLANT_NO_CALL)
#elif defined(PLANT_OTHER_REGISTER)
    blr x3
#elif defined(PLANT_CALL_THROUGH_MEMORY)
    ldr x9, [x9]
    blr x9
#elif defined(PLANT_TAIL_JUMP)
    br x9
#else
    blr x9
#endif
#ifdef PLANT_SECOND_CALL
    blr x9
#endif
#ifdef PLANT_CALL_OUTSIDE
    bl malloc
#endif
#ifdef PLANT_CALL_ITSELF
    bl .Lsecond
#endif
#ifdef PLANT_SYSTEM_CALL
    svc #0
#endif
    ldr x11, [sp, #16]
    cbz x11, 2f
    ldr x12, [x11]
    add x12, x12, #1
    str x12, [x11]
2:
    ldp x29, x30, [sp], #32
#if defined(PLANT_NO_RETURN)
    nop
#elif defined(PLANT_RETURN_ELSEWHERE)
    ret x9
#else
    ret
#endif
.Lsecond:
#ifdef PLANT_CALL_ITSELF
    ret
#endif
#else
#error "no fixture for this architecture"
#endif
    .size NAME, . - NAME
#ifndef PLANT_UNLISTED_NAME
    .globl omx_abi_call6d
    .set omx_abi_call6d, omx_abi_call6
#endif
#ifdef PLANT_SECOND_FUNCTION
    .globl omx_abi_call6f
omx_abi_call6f:
#if defined(__x86_64__)
    callq *%rsi
#else
    blr x1
#endif
    ret
#endif
#ifdef PLANT_OTHER_SECTION
    .section .text.other, "ax", %progbits
    ret
#endif
    .section .note.GNU-stack, "", %progbits
