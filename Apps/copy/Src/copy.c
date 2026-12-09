/* User-space copy. Raw syscalls only. No kernel headers.
 *
 * gcc -nostdlib -static -ffreestanding -fno-stack-protector \
 *     -O2 -o ../copy crt0.S copy.c -e _start
 */

typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;

#define NULL ((void *)0)

#define SYS_READ    0
#define SYS_WRITE   1
#define SYS_OPEN    2
#define SYS_CLOSE   3
#define SYS_EXIT    60

#define O_RDONLY    00000000
#define O_WRONLY    00000001
#define O_CREAT     00000100
#define O_TRUNC     00001000

#define CHUNK       65536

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
static void w2(const char *s)  { syscall6(SYS_WRITE, 2, (u64)s, slen(s), 0,0,0); }
static void w2num(i64 v) {
    char buf[32];
    int i = 0;
    if (v == 0) { w2("0"); return; }
    if (v < 0) { w2("-"); v = -v; }
    while (v > 0 && i < 31) { buf[i++] = '0' + (v % 10); v /= 10; }
    char out[32]; int j = 0;
    while (i > 0) out[j++] = buf[--i];
    out[j] = '\0';
    w2(out);
}

static void err(const char *prefix, const char *s, i64 code) {
    w2("copy: ");
    if (prefix) w2(prefix);
    if (s) w2(s);
    if (code != 0) { w2(" ("); w2num(code); w2(")"); }
    w2("\n");
}

/* Open with explicit mode (for O_CREAT). */
static i64 open3(const char *path, u32 flags, u32 mode) {
    return (i64)syscall6(SYS_OPEN, (u64)path, flags, mode, 0,0,0);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        err(NULL, "usage: copy <src> <dst>", 0);
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }
    if (argc > 3) {
        err(NULL, "too many arguments", 0);
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }

    const char *src = argv[1];
    const char *dst = argv[2];

    i64 sfd = (i64)syscall6(SYS_OPEN, (u64)src, O_RDONLY, 0, 0,0,0);
    if (sfd < 0) {
        err("cannot open '", src, -sfd);
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }

    i64 dfd = open3(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dfd < 0) {
        err("cannot create '", dst, -dfd);
        syscall6(SYS_CLOSE, (u64)sfd, 0,0,0,0,0);
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }

    /* Heap isn't available; use stack. 64 KB chunk is fine. */
    unsigned char buf[CHUNK];
    u64 total = 0;

    for (;;) {
        i64 got = (i64)syscall6(SYS_READ, (u64)sfd, (u64)buf, CHUNK, 0,0,0);
        if (got < 0) {
            err("read failed", NULL, -got);
            break;
        }
        if (got == 0) break;   /* EOF */

        u64 remaining = (u64)got;
        u64 off = 0;
        while (remaining > 0) {
            i64 wr = (i64)syscall6(SYS_WRITE, (u64)dfd,
                                   (u64)(buf + off), remaining, 0,0,0);
            if (wr <= 0) {
                err("write failed", NULL, wr < 0 ? -wr : 0);
                syscall6(SYS_CLOSE, (u64)dfd, 0,0,0,0,0);
                syscall6(SYS_CLOSE, (u64)sfd, 0,0,0,0,0);
                syscall6(SYS_EXIT, 1, 0,0,0,0,0);
            }
            off       += (u64)wr;
            remaining -= (u64)wr;
        }
        total += (u64)got;
    }

    syscall6(SYS_CLOSE, (u64)dfd, 0,0,0,0,0);
    syscall6(SYS_CLOSE, (u64)sfd, 0,0,0,0,0);

    /* Print a short success message. */
    {
        const char *p = "'";
        syscall6(SYS_WRITE, 1, (u64)"copy: ", 6, 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)p, 1, 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)src, slen(src), 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)p, 1, 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)" -> ", 4, 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)p, 1, 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)dst, slen(dst), 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)p, 1, 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)" (", 2, 0,0,0);
        /* Manual number printing */
        char nbuf[32]; int ni = 0; u64 v = total;
        if (v == 0) nbuf[ni++] = '0';
        else { char tmp[32]; int ti = 0;
               while (v) { tmp[ti++] = '0' + (v % 10); v /= 10; }
               while (ti) nbuf[ni++] = tmp[--ti]; }
        nbuf[ni] = '\0';
        syscall6(SYS_WRITE, 1, (u64)nbuf, (u64)ni, 0,0,0);
        syscall6(SYS_WRITE, 1, (u64)" bytes)\n", 8, 0,0,0);
    }

    return 0;
}