/* User-space umount. Raw syscalls only. No kernel headers.
 *
 * gcc -nostdlib -static -ffreestanding -fno-stack-protector \
 *     -O2 -o ../umount crt0.S umount.c -e _start
 *
 * Usage:
 *   umount <target>
 *
 * The kernel umount2() syscall expects a drive name, not a mount
 * point path. Both "SATA0" and "SATA0::/" are accepted; anything
 * after ':' is ignored.
 */

typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;

#define NULL ((void *)0)

#define SYS_WRITE       1
#define SYS_EXIT       60
#define SYS_UMOUNT2   166

#define MNT_FORCE       0x00000001
#define MNT_DETACH      0x00000002

static inline u64 syscall3(u64 n, u64 a, u64 b, u64 c) {
    u64 r;
    __asm__ volatile (
        "mov %1, %%rax\n\t" "mov %2, %%rdi\n\t" "mov %3, %%rsi\n\t"
        "mov %4, %%rdx\n\t" "syscall\n\t"       "mov %%rax, %0"
        : "=r"(r) : "r"(n),"r"(a),"r"(b),"r"(c)
        : "rax","rcx","r11","rdi","rsi","rdx","memory"
    );
    return r;
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void w1(const char *s) { syscall3(SYS_WRITE, 1, (u64)s, slen(s)); }
static void w2(const char *s) { syscall3(SYS_WRITE, 2, (u64)s, slen(s)); }

static int eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void usage(void) {
    w2("Usage: unmount <target>\n");
    w2("  target  - drive name (SATA0, NVME1, ...) or mount point\n");
    w2("            (SATA0::/, SATA0::/path)\n");
    w2("\n");
    w2("Options are not supported yet (MNT_FORCE, MNT_DETACH).\n");
}

static const char *errstr(i64 code) {
    /* Kernel returns -errno (Linux ABI). */
    switch (-code) {
        case 1:  return "operation not permitted";
        case 2:  return "no such file or directory";
        case 12: return "out of memory";
        case 14: return "bad address";
        case 16: return "device or resource busy";
        case 22: return "invalid argument";
        case 5:  return "I/O error";
        default: return "cannot unmount";
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage();
        syscall3(SYS_EXIT, 1, 0, 0);
    }
    if (argc > 2) {
        w2("unmount: too many arguments\n");
        syscall3(SYS_EXIT, 1, 0, 0);
    }

    const char *target = argv[1];

    i64 r = (i64)syscall3(SYS_UMOUNT2, (u64)target, 0, 0);
    if (r < 0) {
        w2("unmount: ");
        w2(target);
        w2(": ");
        w2(errstr(r));
        w2("\n");
        syscall3(SYS_EXIT, 1, 0, 0);
    }

    return 0;
}