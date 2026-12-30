; SYSCALL input: user stack, IF cleared (SFMASK).
; We switch to TSS.RSP0, process the call and return via IRETQ.
[BITS 64]
default rel
extern SyscallHandler
extern SignalCheckAndDeliver

%define PERCPU_SYSCALL_STACKTOP  0x30
%define PERCPU_SYSCALL_USERRSP   0x38
%define PERCPU_SYSCALL_FRAME     0x50

USER_CS equ 0x1B
USER_SS equ 0x23

%macro POP_GPRS 0
pop rax
pop rcx
pop rdx
pop rbx
pop rbp
pop rsi
pop rdi
pop r8
pop r9
pop r10
pop r11
pop r12
pop r13
pop r14
pop r15
%endmacro

global SyscallEntry
SyscallEntry:
    ; Switch to kernel stack
    mov [gs:PERCPU_SYSCALL_USERRSP], rsp
    mov rsp, [gs:PERCPU_SYSCALL_STACKTOP]
    and rsp, ~0xF

    ; Build full InterruptFrame (including fake ErrorCode)
    push USER_SS
    push qword [gs:PERCPU_SYSCALL_USERRSP]
    push r11                        ; RFLAGS
    push USER_CS
    push rcx                        ; RIP
    push 0                          ; Fake ErrorCode (8 bytes)
    push r15
    push r14
    push r13
    push r12
    push r11
    push r10
    push r9
    push r8
    push rdi
    push rsi
    push rbp
    push rbx
    push rdx
    push rcx
    push rax                        ; RSP now points to RAX field

    ; Save pointer to InterruptFrame for rt_sigreturn
    mov [gs:PERCPU_SYSCALL_FRAME], rsp
    cld
    sti

    ; Translate user ABI to SysV ABI for C call
    push r9
    mov r9, r8
    mov r8, r10
    mov rcx, rdx
    mov rdx, rsi
    mov rsi, rdi
    mov rdi, rax
    call SyscallHandler
    add rsp, 8

    ; Save syscall result into RAX field of InterruptFrame
    mov [rsp], rax
    cli

    ; ========================================================================
    ; SIGNAL DELIVERY
    ; Pass pointer to InterruptFrame (R15 field) to SignalCheckAndDeliver.
    ; FramePtr = RSP - 112 (14 registers * 8 bytes before RAX)
    ; ========================================================================
    mov rdi, rsp
    call SignalCheckAndDeliver

    ; Restore RAX (SignalCheckAndDeliver may have modified it to -EINTR)
    mov rax, [rsp]

    ; 1. Pop all 15 GPRs. RSP will now point to the fake ErrorCode.
    POP_GPRS
    
    ; 2. Skip the fake ErrorCode (8 bytes). RSP will now point to RIP.
    add rsp, 8

    ; 3. Return to user space
    iretq

; ============================================================================
; INT 0x80 (Legacy syscall)
; ============================================================================
global SyscallInt80Handler
SyscallInt80Handler:
    ; INT 0x80 pushes SS, RSP, RFLAGS, CS, RIP, ErrorCode automatically
    ; So we just need to push GPRs
    push r15
    push r14
    push r13
    push r12
    push r11
    push r10
    push r9
    push r8
    push rdi
    push rsi
    push rbp
    push rbx
    push rdx
    push rcx
    push rax

    mov [gs:PERCPU_SYSCALL_FRAME], rsp

    ; Translate user ABI to SysV ABI
    push r9
    mov r9, r8
    mov r8, r10
    mov rcx, rdx
    mov rdx, rsi
    mov rsi, rdi
    mov rdi, rax
    call SyscallHandler
    add rsp, 8

    ; Save result
    mov [rsp], rax
    cli

    ; ========================================================================
    ; SIGNAL DELIVERY
    ; ========================================================================
    mov rdi, rsp
    call SignalCheckAndDeliver

    ; Restore RAX
    mov rax, [rsp]

    ; 1. Pop all 15 GPRs. RSP will now point to the CPU-pushed ErrorCode.
    POP_GPRS
    
    ; 2. Skip the ErrorCode (8 bytes). RSP will now point to RIP.
    add rsp, 8
    
    ; 3. Return to user space
    iretq

section .note.GNU-stack