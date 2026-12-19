.globl TimerIsr
.extern TimerHandler
.extern ScheduleFromIsr

TimerIsr:
    push %r15
    push %r14
    push %r13
    push %r12
    push %r11
    push %r10
    push %r9
    push %r8
    push %rdi
    push %rsi
    push %rbp
    push %rbx
    push %rdx
    push %rcx
    push %rax

    call TimerHandler

    sub $8, %rsp

    lea 8(%rsp), %rdi
    mov %rsp, %rsi
    
    call ScheduleFromIsr
    
    mov (%rsp), %rsp

    pop %rax
    pop %rcx
    pop %rdx
    pop %rbx
    pop %rbp
    pop %rsi
    pop %rdi
    pop %r8
    pop %r9
    pop %r10
    pop %r11
    pop %r12
    pop %r13
    pop %r14
    pop %r15

    iretq

.section .note.GNU-stack
