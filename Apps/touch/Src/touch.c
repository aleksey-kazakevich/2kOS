/* User-space touch. */
typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;

#define SYS_WRITE   1
#define SYS_OPEN    2
#define SYS_CLOSE   3
#define SYS_EXIT    60

#define O_WRONLY    00000001
#define O_CREAT     00000100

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
static void w2(const char *s) { syscall3(SYS_WRITE, 2, (u64)s, slen(s)); }

int main(int argc, char **argv) {
    if (argc < 2) { w2("touch: usage: touch <file>\n"); syscall3(SYS_EXIT,1,0,0); }
    if (argc > 2) { w2("touch: too many arguments\n"); syscall3(SYS_EXIT,1,0,0); }

    /* open(O_CREAT|O_WRONLY, 0644). If the file exists, O_CREAT is a no-op. */
    i64 fd = (i64)syscall3(SYS_OPEN, (u64)argv[1], O_WRONLY | O_CREAT, 0644);
    if (fd < 0) {
        w2("touch: cannot create ");
        w2(argv[1]);
        w2("\n");
        syscall3(SYS_EXIT, 1, 0, 0);
    }
    syscall3(SYS_CLOSE, (u64)fd, 0, 0);
    return 0;
}