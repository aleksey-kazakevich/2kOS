/* User-space cd. Raw syscalls only. */
typedef unsigned long u64;
typedef long i64;
#define NULL ((void *)0)
#define SYS_WRITE  1
#define SYS_EXIT   60
#define SYS_CHDIR  80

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
static void err(const char *s, const char *suffix) {
    w2("cd: "); if (s) w2(s); if (suffix) w2(suffix); w2("\n");
}
int main(int argc, char **argv) {
    if (argc < 2) {
        u64 r = syscall6(SYS_CHDIR, (u64)"/", 0,0,0,0,0);
        if ((i64)r < 0) { err(NULL, "cannot go to root"); syscall6(SYS_EXIT, 1, 0,0,0,0,0); }
        return 0;
    }
    if (argc > 2) { err(NULL, "too many arguments"); syscall6(SYS_EXIT, 1, 0,0,0,0,0); }
    u64 r = syscall6(SYS_CHDIR, (u64)argv[1], 0,0,0,0,0);
    if ((i64)r < 0) {
        i64 code = (i64)r;
        if (code == -2)       err(argv[1], ": no such directory");
        else if (code == -20) err(argv[1], ": not a directory");
        else if (code == -13) err(argv[1], ": permission denied");
        else                  err(argv[1], ": cannot chdir");
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }
    return 0;
}