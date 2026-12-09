/* User-space echo. Raw syscalls only. No kernel headers. */

/* gcc -nostdlib -static -ffreestanding -fno-stack-protector \
    -O2 -o ../echo crt0.S echo.c -e _start */

typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;
typedef int                i32;

#define SYS_WRITE       1
#define SYS_EXIT        60
#define SYS_KOBJ_OPEN   1100
#define SYS_KOBJ_CLOSE  1101
#define SYS_KOBJ_WRITE  1103

#define KOBJ_ACCESS_WRITE 2

static inline u64 syscall6(u64 n, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
    u64 r;
    __asm__ volatile (
        "mov %1, %%rax\n\t" "mov %2, %%rdi\n\t" "mov %3, %%rsi\n\t"
        "mov %4, %%rdx\n\t" "mov %5, %%r10\n\t" "mov %6, %%r8\n\t"
        "mov %7, %%r9\n\t"  "syscall\n\t"       "mov %%rax, %0"
        : "=r"(r)
        : "r"(n),"r"(a),"r"(b),"r"(c),"r"(d),"r"(e),"r"(f)
        : "rax","rcx","r11","rdi","rsi","rdx","r10","r8","r9","memory"
    );
    return r;
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void w1(const char *s) { syscall6(SYS_WRITE, 1, (u64)s, slen(s), 0,0,0); }
static void w2(const char *s) { syscall6(SYS_WRITE, 2, (u64)s, slen(s), 0,0,0); }

static int eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

int main(int argc, char **argv) {
    int redir = -1;
    for (int i = 1; i < argc; i++) {
        if (eq(argv[i], ">")) { redir = i; break; }
    }

    if (redir < 0) {
        if (argc < 2) { w1("\n"); return 0; }
        for (int i = 1; i < argc; i++) {
            w1(argv[i]);
            if (i < argc - 1) w1(" ");
        }
        w1("\n");
        return 0;
    }

    if (redir + 1 >= argc) { w2("echo: missing path after '>'\n"); return 1; }
    if (redir == 1)        { w2("echo: empty text before '>'\n");  return 1; }

    u64 h = syscall6(SYS_KOBJ_OPEN, (u64)argv[redir + 1],
                     KOBJ_ACCESS_WRITE, 0,0,0,0);
    if (h == (u64)-1) { w2("echo: cannot open\n"); return 1; }

    for (int i = 1; i < redir; i++) {
        u64 len = slen(argv[i]);
        if (syscall6(SYS_KOBJ_WRITE, h, (u64)argv[i], len, 0,0,0) != len) {
            w2("echo: write failed\n");
            syscall6(SYS_KOBJ_CLOSE, h, 0,0,0,0,0);
            return 1;
        }
        if (i < redir - 1) syscall6(SYS_KOBJ_WRITE, h, (u64)" ", 1, 0,0,0);
    }
    syscall6(SYS_KOBJ_WRITE, h, (u64)"\n", 1, 0,0,0);
    syscall6(SYS_KOBJ_CLOSE, h, 0,0,0,0,0);
    return 0;
}