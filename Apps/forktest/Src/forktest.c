/* forktest — исправленная версия для Linux x86_64 */

typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;
typedef int                i32;
typedef unsigned char      u8;

#define SYS_FORK     57
#define SYS_WAIT4    61
#define SYS_EXIT     60
#define SYS_GETPID   39
#define SYS_GETPPID  110
#define SYS_WRITE    1

#define WNOHANG      1

/* Правильные syscall wrappers с constraints */
static inline u64 syscall0(u64 n) {
    u64 r;
    __asm__ volatile (
        "syscall"
        : "=a"(r) : "a"(n)
        : "rcx", "r11", "memory"
    );
    return r;
}

static inline u64 syscall1(u64 n, u64 a) {
    u64 r;
    __asm__ volatile (
        "syscall"
        : "=a"(r) : "a"(n), "D"(a)
        : "rcx", "r11", "memory"
    );
    return r;
}

static inline u64 syscall3(u64 n, u64 a, u64 b, u64 c) {
    u64 r;
    __asm__ volatile (
        "syscall"
        : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c)
        : "rcx", "r11", "memory"
    );
    return r;
}

static inline u64 syscall4(u64 n, u64 a, u64 b, u64 c, u64 d) {
    u64 r;
    __asm__ volatile (
        "syscall"
        : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(d)
        : "rcx", "r11", "memory"
    );
    return r;
}

static inline u64 sys_write(int fd, const void *buf, u64 len) {
    return syscall3(SYS_WRITE, fd, (u64)buf, len);
}
static inline i64 sys_fork(void)           { return (i64)syscall0(SYS_FORK); }
static inline u64 sys_getpid(void)         { return syscall0(SYS_GETPID); }
static inline u64 sys_getppid(void)        { return syscall0(SYS_GETPPID); }
static inline void sys_exit(int code)      { syscall1(SYS_EXIT, code); for (;;) {} }
static inline i64 sys_wait4(i64 pid, i32 *st, i32 opt, void *ru) {
    return (i64)syscall4(SYS_WAIT4, (u64)pid, (u64)st, (u64)opt, (u64)ru);
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void puts(const char *s) { sys_write(1, s, slen(s)); }

static void putdec(i64 v) {
    char buf[24]; int i = 0;
    if (v < 0) { sys_write(1, "-", 1); v = -v; }
    if (v == 0) { sys_write(1, "0", 1); return; }
    while (v > 0 && i < 23) { buf[i++] = '0' + (v % 10); v /= 10; }
    while (i > 0) { sys_write(1, &buf[--i], 1); }
}

static int passed = 0;
static int failed = 0;

static void ok(const char *name) {
    puts("  [ OK ] "); puts(name); puts("\n");
    passed++;
}
static void fail(const char *name, const char *reason) {
    puts("  [FAIL] "); puts(name); puts(": "); puts(reason); puts("\n");
    failed++;
}

/* Test 1: basic fork + wait4 */
static void test_basic_fork(void) {
    puts("\n--- Test 1: basic fork + wait4 ---\n");
    i64 pid = sys_fork();
    if (pid < 0) { fail("fork", "syscall failed"); return; }

    if (pid == 0) {
        puts("  [child]  hello, my pid=");
        putdec(sys_getpid());
        puts(", ppid=");
        putdec(sys_getppid());
        puts("\n");
        sys_exit(0);
    }

    puts("  [parent] child pid=");
    putdec(pid);
    puts("\n");

    i32 status = 0;
    i64 r = sys_wait4(pid, &status, 0, 0);
    if (r != pid) { fail("wait4", "wrong return"); return; }

    int exitcode = (status >> 8) & 0xFF;
    if (exitcode != 0) { fail("exit code", "expected 0"); return; }
    ok("basic fork + wait4");
}

/* Test 2: Copy-on-Write */
static volatile int cow_value = 42;

static void test_cow(void) {
    puts("\n--- Test 2: copy-on-write ---\n");
    cow_value = 42;

    i64 pid = sys_fork();
    if (pid < 0) { fail("fork", "failed"); return; }

    if (pid == 0) {
        cow_value = 100;
        if (cow_value != 100) sys_exit(1);
        sys_exit(0);
    }

    i32 status = 0;
    sys_wait4(pid, &status, 0, 0);
    int child_exit = (status >> 8) & 0xFF;
    if (child_exit != 0) { fail("child cow_value", "not 100"); return; }

    if (cow_value != 42) { fail("parent cow_value", "was modified!"); return; }
    ok("copy-on-write");
}

/* Test 3: PID / PPID inheritance — ИСПРАВЛЕНО */
static void test_pid_ppid(void) {
    puts("\n--- Test 3: pid / ppid inheritance ---\n");
    u64 my_pid = sys_getpid();

    i64 pid = sys_fork();
    if (pid < 0) { fail("fork", "failed"); return; }

    if (pid == 0) {
        /* Ребёнок: проверяем только ppid, т.к. pid в ребёнке = 0 */
        u64 child_ppid = sys_getppid();
        if (child_ppid != my_pid) sys_exit(3);
        sys_exit(0);
    }

    /* Родитель: pid = PID ребёнка */
    i32 status = 0;
    sys_wait4(pid, &status, 0, 0);
    int ec = (status >> 8) & 0xFF;
    if (ec == 3) { fail("child getppid", "mismatch"); return; }
    if (ec != 0) { fail("pid/ppid", "unknown error"); return; }
    ok("pid / ppid inheritance");
}

/* Test 4: exit code propagation */
static void test_exit_code(void) {
    puts("\n--- Test 4: exit code propagation ---\n");
    i64 pid = sys_fork();
    if (pid < 0) { fail("fork", "failed"); return; }

    if (pid == 0) {
        sys_exit(42);
    }

    i32 status = 0;
    sys_wait4(pid, &status, 0, 0);
    int ec = (status >> 8) & 0xFF;
    if (ec != 42) { fail("exit code", "expected 42"); return; }
    ok("exit code propagation");
}

/* Test 5: multiple children + wait4(-1) */
static void test_multiple(void) {
    puts("\n--- Test 5: multiple children + wait4(-1) ---\n");
    const int N = 5;
    int child_pids[5];

    for (int i = 0; i < N; i++) {
        i64 pid = sys_fork();
        if (pid < 0) { fail("fork", "failed in loop"); return; }
        if (pid == 0) {
            sys_exit(10 + i);
        }
        child_pids[i] = (int)pid;
    }

    int seen[5] = {0, 0, 0, 0, 0};
    for (int i = 0; i < N; i++) {
        i32 status = 0;
        i64 r = sys_wait4(-1, &status, 0, 0);
        if (r <= 0) { fail("wait4(-1)", "no child reaped"); return; }
        int ec = (status >> 8) & 0xFF;
        int idx = ec - 10;
        if (idx < 0 || idx >= N) { fail("exit code", "unexpected"); return; }
        seen[idx] = 1;
    }

    for (int i = 0; i < N; i++) {
        if (!seen[i]) { fail("reaping", "missed a child"); return; }
    }
    ok("multiple children (5)");
}

/* Test 6: WNOHANG */
static void test_wnohang(void) {
    puts("\n--- Test 6: WNOHANG ---\n");
    i64 pid = sys_fork();
    if (pid < 0) { fail("fork", "failed"); return; }

    if (pid == 0) {
        volatile u64 dummy = 0;
        for (u64 k = 0; k < 50000000ULL; k++) dummy += k;
        sys_exit(7);
    }

    i32 status = 0;
    i64 r = sys_wait4(pid, &status, WNOHANG, 0);
    if (r == pid) {
        puts("  [info]  child exited before WNOHANG check\n");
    } else if (r == 0) {
        puts("  [info]  WNOHANG: child still running, waiting normally\n");
    } else {
        fail("wait4 WNOHANG", "unexpected return");
        sys_wait4(pid, 0, 0, 0);
        return;
    }

    status = 0;
    r = sys_wait4(pid, &status, 0, 0);
    if (r != pid) { fail("wait4 normal", "wrong return"); return; }
    int ec = (status >> 8) & 0xFF;
    if (ec != 7) { fail("exit code", "expected 7"); return; }
    ok("WNOHANG");
}

/* Test 7: nested fork */
static void test_nested(void) {
    puts("\n--- Test 7: nested fork (chain) ---\n");
    u64 root_pid = sys_getpid();

    i64 c1 = sys_fork();
    if (c1 < 0) { fail("fork1", "failed"); return; }

    if (c1 == 0) {
        u64 c1_pid = sys_getpid();
        if (sys_getppid() != root_pid) sys_exit(1);

        i64 c2 = sys_fork();
        if (c2 < 0) sys_exit(2);

        if (c2 == 0) {
            if (sys_getppid() != (u64)c1_pid) sys_exit(3);
            sys_exit(99);
        }

        i32 st = 0;
        sys_wait4(c2, &st, 0, 0);
        int gc_exit = (st >> 8) & 0xFF;
        sys_exit(gc_exit == 99 ? 0 : 4);
    }

    i32 st = 0;
    sys_wait4(c1, &st, 0, 0);
    int ec = (st >> 8) & 0xFF;
    if (ec != 0) { fail("nested chain", "bad exit code"); return; }
    ok("nested fork chain");
}

/* Test 8: stress */
static void test_stress(void) {
    puts("\n--- Test 8: stress (20 forks) ---\n");
    const int N = 20;

    for (int i = 0; i < N; i++) {
        i64 pid = sys_fork();
        if (pid < 0) { fail("stress fork", "failed"); return; }
        if (pid == 0) {
            sys_exit(i & 0xFF);
        }
    }

    int reaped = 0;
    for (int i = 0; i < N; i++) {
        i32 st = 0;
        i64 r = sys_wait4(-1, &st, 0, 0);
        if (r <= 0) { fail("stress wait4", "failed"); return; }
        reaped++;
    }

    if (reaped != N) { fail("stress", "not all children reaped"); return; }
    ok("stress (20 forks)");
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    puts("\n========================================\n");
    puts("  forktest - 2kOS fork/wait4 test suite\n");
    puts("========================================\n");
    puts("  parent pid = ");
    putdec(sys_getpid());
    puts("\n");

    test_basic_fork();
    test_cow();
    test_pid_ppid();
    test_exit_code();
    test_multiple();
    test_wnohang();
    test_nested();
    test_stress();

    puts("\n========================================\n");
    puts("  results: ");
    putdec(passed);
    puts(" passed, ");
    putdec(failed);
    puts(" failed\n");
    puts("========================================\n");

    sys_exit(failed ? 1 : 0);
    return 0;
}
