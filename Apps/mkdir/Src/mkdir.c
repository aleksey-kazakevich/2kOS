/* User-space mkdir. Raw syscalls only. No kernel headers.
 *
 * gcc -nostdlib -static -ffreestanding -fno-stack-protector \
 *     -O2 -o ../mkdir crt0.S mkdir.c -e _start
 */

typedef unsigned long      u64;
typedef long               i64;

#define NULL ((void *)0)

#define SYS_WRITE   1
#define SYS_EXIT    60
#define SYS_MKDIR   83

static inline u64 syscall3(u64 n, u64 a, u64 b, u64 c) {
    u64 r;
    __asm__ volatile (
        "mov %1, %%rax\n\t" "mov %2, %%rdi\n\t" "mov %3, %%rsi\n\t"
        "mov %4, %%rdx\n\t" "syscall\n\t"       "mov %%rax, %0"
        : "=r"(r)
        : "r"(n),"r"(a),"r"(b),"r"(c)
        : "rax","rcx","r11","rdi","rsi","rdx","memory"
    );
    return r;
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void w1(const char *s) { syscall3(SYS_WRITE, 1, (u64)s, slen(s)); }
static void w2(const char *s) { syscall3(SYS_WRITE, 2, (u64)s, slen(s)); }

static void err(const char *prefix, const char *s, i64 code) {
    w2("mkdir: ");
    if (prefix) w2(prefix);
    if (s) w2(s);
    if (code != 0) {
        char buf[24]; int i = 0; i64 v = -code;
        if (v == 0) buf[i++] = '0';
        else { char t[24]; int j = 0;
               while (v > 0) { t[j++] = '0' + (v % 10); v /= 10; }
               while (j > 0) buf[i++] = t[--j]; }
        buf[i] = '\0';
        w2(" (-"); w2(buf); w2(")");
    }
    w2("\n");
}

int main(int argc, char **argv) {
    if (argc < 2) {
        err(NULL, "usage: mkdir <path>", 0);
        syscall3(SYS_EXIT, 1, 0, 0);
    }
    if (argc > 2) {
        err(NULL, "too many arguments", 0);
        syscall3(SYS_EXIT, 1, 0, 0);
    }

    i64 r = (i64)syscall3(SYS_MKDIR, (u64)argv[1], 0755, 0);
    if (r < 0) {
        err(argv[1], NULL, r);
        syscall3(SYS_EXIT, 1, 0, 0);
    }
    return 0;
}