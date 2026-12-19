/* pipetest — fork + pipe demo for 2kOS
 *
 * Parent writes "Hello from parent!" into the pipe.
 * Child  reads it and prints to stdout.
 *
 * gcc -nostdlib -static -ffreestanding -fno-stack-protector \
 *     -O2 -o ../pipetest crt0.S pipetest.c -e _start
 */
typedef unsigned long u64;
typedef long i64;
typedef int i32;
typedef unsigned int u32;

#define SYS_WRITE   1
#define SYS_READ    0
#define SYS_PIPE    22
#define SYS_FORK    57
#define SYS_EXIT    60
#define SYS_CLOSE   3

static inline u64 syscall1(u64 n, u64 a) {
    u64 r;
    __asm__ volatile ("syscall" : "=a"(r) : "a"(n), "D"(a)
                      : "rcx", "r11", "memory");
    return r;
}
static inline u64 syscall3(u64 n, u64 a, u64 b, u64 c) {
    u64 r;
    __asm__ volatile ("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c)
                      : "rcx", "r11", "memory");
    return r;
}

static void w1(const char *s) {
    u64 len = 0; while (s[len]) len++;
    syscall3(SYS_WRITE, 1, (u64)s, len);
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }

int main(void) {
    int fds[2];
    i64 r = syscall1(SYS_PIPE, (u64)fds);
    if (r < 0) { w1("pipetest: pipe() failed\n"); syscall1(SYS_EXIT, 1); }

    i64 pid = (i64)syscall1(SYS_FORK, 0);
    if (pid < 0) { w1("pipetest: fork() failed\n"); syscall1(SYS_EXIT, 1); }

    if (pid == 0) {
        /* ---- CHILD: read from pipe ---- */
        syscall1(SYS_CLOSE, fds[1]);

        char buf[128];
        i64 n = syscall3(SYS_READ, fds[0], (u64)buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            w1("child read: ");
            w1(buf);
            w1("\n");
        } else if (n == 0) {
            w1("child: got EOF\n");
        } else {
            w1("child: read error\n");
        }
        syscall1(SYS_CLOSE, fds[0]);
        syscall1(SYS_EXIT, 0);
    }

    /* ---- PARENT: write to pipe ---- */
    syscall1(SYS_CLOSE, fds[0]);   /* close read end */

    const char *msg = "Hello from parent!";
    i64 w = syscall3(SYS_WRITE, fds[1], (u64)msg, slen(msg));
    if (w < 0) w1("pipetest: write failed\n");

    syscall1(SYS_CLOSE, fds[1]);   /* close write end → child sees EOF */

    /* Wait for child (simplified: just sleep) */
    for (volatile int i = 0; i < 50000000; i++) {}

    w1("pipetest: done\n");
    syscall1(SYS_EXIT, 0);
    return 0;
}