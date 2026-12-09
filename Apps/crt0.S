# crt0.S - Minimal C runtime for 2kOS user-space binaries
.code64
.section .text
.global _start
.extern main
.extern _exit

_start:
    # Align stack to 16 bytes
    xor %rbp, %rbp
    mov (%rsp), %rdi        # argc
    lea 8(%rsp), %rsi       # argv
    # Align stack
    and $-16, %rsp
    call main
    # Exit with return value from main
    mov %eax, %edi
    mov $60, %eax           # SYS_EXIT
    syscall
    # Should not reach here
1:  hlt
    jmp 1b

.section .note.GNU-stack