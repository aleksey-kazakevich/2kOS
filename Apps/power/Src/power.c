/* User-space power. Linux-compatible syscalls only.
 *
 * gcc -nostdlib -static -ffreestanding -fno-stack-protector \
 *     -O2 -o ../power crt0.S power.c -e _start
 *
 * Usage:
 *   power -s | --shutdown    power off
 *   power -r | --reboot      reboot
 *   power -h | --halt        halt
 *
 * Root only (euid == 0).
 */

typedef unsigned long      u64;
typedef long               i64;

#define SYS_WRITE       1
#define SYS_EXIT        60
#define SYS_GETEUID     107
#define SYS_REBOOT      169

#define LINUX_REBOOT_MAGIC1              0x28121969
#define LINUX_REBOOT_MAGIC2              0x05121996

#define LINUX_REBOOT_CMD_RESTART         0x01234567
#define LINUX_REBOOT_CMD_HALT            0xCdef0123
#define LINUX_REBOOT_CMD_POWER_OFF       0x4321fedc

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

static void usage(void) {
    w2("Usage: power <option>\n");
    w2("  -s, --shutdown   Power off the system\n");
    w2("  -r, --reboot     Reboot the system\n");
    w2("  -h, --halt       Halt the system (no power-off)\n");
}

static void do_reboot(u64 cmd) {
    u64 r = syscall6(SYS_REBOOT,
                     LINUX_REBOOT_MAGIC1,
                     LINUX_REBOOT_MAGIC2,
                     cmd,
                     0, 0, 0);
    (void)r;
    w2("power: syscall failed\n");
    syscall6(SYS_EXIT, 1, 0,0,0,0,0);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage();
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }

    /* Root check */
    u64 euid = syscall6(SYS_GETEUID, 0,0,0,0,0,0);
    if (euid != 0) {
        w2("power: permission denied (root only)\n");
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }

    const char *opt = argv[1];

    if (eq(opt, "-s") || eq(opt, "--shutdown") ||
        eq(opt, "shutdown") || eq(opt, "poweroff")) {
        w1("Shutting down...\n");
        do_reboot(LINUX_REBOOT_CMD_POWER_OFF);
    }
    if (eq(opt, "-r") || eq(opt, "--reboot") ||
        eq(opt, "reboot") || eq(opt, "restart")) {
        w1("Rebooting...\n");
        do_reboot(LINUX_REBOOT_CMD_RESTART);
    }
    if (eq(opt, "-h") || eq(opt, "--halt") || eq(opt, "halt")) {
        w1("Halting...\n");
        do_reboot(LINUX_REBOOT_CMD_HALT);
    }

    w2("power: unknown option: ");
    w2(opt);
    w2("\n");
    usage();
    syscall6(SYS_EXIT, 1, 0,0,0,0,0);
}
