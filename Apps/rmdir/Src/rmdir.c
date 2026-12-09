/* User-space rmdir. */
typedef unsigned long      u64;
typedef long               i64;

#define SYS_WRITE   1
#define SYS_EXIT    60
#define SYS_RMDIR   84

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

int main(int argc, char **argv) {
    if (argc < 2) { w2("rmdir: usage: rmdir <path>\n"); syscall3(SYS_EXIT,1,0,0); }
    if (argc > 2) { w2("rmdir: too many arguments\n");       syscall3(SYS_EXIT,1,0,0); }

    i64 r = (i64)syscall3(SYS_RMDIR, (u64)argv[1], 0, 0);
    if (r < 0) { w2("rmdir: "); w2(argv[1]); w2("\n"); syscall3(SYS_EXIT,1,0,0); }
    return 0;
}