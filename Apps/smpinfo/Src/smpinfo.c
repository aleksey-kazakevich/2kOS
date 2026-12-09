/* User-space smpinfo. Raw syscalls only. No kernel headers.
 *
 * gcc -nostdlib -static -ffreestanding -fno-stack-protector \
 *     -O2 -o ../smpinfo crt0.S smpinfo.c -e _start
 */

typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;
typedef unsigned char      u8;

#define NULL ((void *)0)

#define SYS_WRITE            1
#define SYS_EXIT            60
#define SYS_2KOS_SMPCOUNT 1123
#define SYS_2KOS_SMPINFO  1124

/* Mirror of the kernel SmpCpuInfo. Must stay in sync. */
typedef struct {
    u32 CpuIndex;
    u32 LapicId;
    u32 AcpiUid;
    u32 Online;
    u32 IsBsp;
    u32 Idle;
    u64 Ticks;
    u64 IpiCount;
    u64 Load;
    u64 MinVruntime;
    u32 RunQueueCount;
    u32 CurrentPid;      /* 0xFFFFFFFF = none */
    char CurrentName[32];
} SmpCpuInfo;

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

static void put_dec(u64 v) {
    char b[24]; int i = 0;
    if (v == 0) b[i++] = '0';
    else { char t[24]; int j = 0;
           while (v) { t[j++] = '0' + (v % 10); v /= 10; }
           while (j) b[i++] = t[--j]; }
    syscall3(SYS_WRITE, 1, (u64)b, (u64)i);
}

static void put_padded(const char *s, int width) {
    int n = (int)slen(s);
    for (int i = n; i < width; i++) w1(" ");
    w1(s);
    for (int i = n; i < width; i++) w1(" ");
}

static void put_dec_padded(u64 v, int width) {
    char b[24]; int i = 0;
    if (v == 0) b[i++] = '0';
    else { char t[24]; int j = 0;
           while (v) { t[j++] = '0' + (v % 10); v /= 10; }
           while (j) b[i++] = t[--j]; }
    b[i] = '\0';
    put_padded(b, width);
}

static void put_str(const char *s) {
    while (*s) syscall3(SYS_WRITE, 1, (u64)s, 1), s++;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    i64 count = (i64)syscall3(SYS_2KOS_SMPCOUNT, 0, 0, 0);
    if (count < 0) {
        w2("smpinfo: cannot query CPU count\n");
        syscall3(SYS_EXIT, 1, 0, 0);
    }

    if (count == 0) {
        w2("smpinfo: no CPUs\n");
        syscall3(SYS_EXIT, 1, 0, 0);
    }

    w1("\n=== SMP CPU Information ===\n");

    u32 online = 0;
    for (u32 i = 0; i < (u32)count; i++) {
        SmpCpuInfo info;
        i64 r = (i64)syscall3(SYS_2KOS_SMPINFO, i, (u64)&info, sizeof(info));
        if (r < 0) {
            w2("smpinfo: cannot read CPU ");
            put_dec(i);
            w2("\n");
            continue;
        }
        if (info.Online) online++;
    }

    w1("Total CPUs: ");
    put_dec((u64)count);
    w1(", Online: ");
    put_dec(online);
    w1("\n\n");

    w1("IDX  LAPIC    ACPIUID  BSP    STATE   LOAD      RUNQ  CURRENT\n");
    w1("---  -------  -------  -----  ------  --------  ----  -------\n");

    for (u32 i = 0; i < (u32)count; i++) {
        SmpCpuInfo info;
        i64 r = (i64)syscall3(SYS_2KOS_SMPINFO, i, (u64)&info, sizeof(info));
        if (r < 0) continue;

        put_dec_padded(i, 3);
        w1("  ");
        put_dec_padded(info.LapicId, 7);
        w1("  ");
        put_dec_padded(info.AcpiUid, 7);
        w1("  ");
        put_padded(info.IsBsp ? "yes" : "no", 5);
        w1("  ");
        put_padded(info.Online ? "online" : "offline", 6);
        w1("  ");
        put_dec_padded(info.Load, 8);
        w1("  ");
        put_dec_padded(info.RunQueueCount, 4);
        w1("  ");

        if (info.CurrentPid == 0xFFFFFFFFu) {
            w1("-");
        } else {
            put_str(info.CurrentName);
            w1(" (");
            put_dec(info.CurrentPid);
            w1(")");
        }
        w1("\n");
    }

    w1("\n");

    /* Also dump the current task's CPU (the one running smpinfo). */
    for (u32 i = 0; i < (u32)count; i++) {
        SmpCpuInfo info;
        i64 r = (i64)syscall3(SYS_2KOS_SMPINFO, i, (u64)&info, sizeof(info));
        if (r < 0) continue;
        if (info.CurrentPid != 0xFFFFFFFFu &&
            info.CurrentName[0] == 's' &&
            info.CurrentName[1] == 'm' &&
            info.CurrentName[2] == 'p' &&
            info.CurrentName[3] == 'i') {
            w1("Current task is running on CPU ");
            put_dec(i);
            w1(" (lapic ");
            put_dec(info.LapicId);
            w1(")\n");
            break;
        }
    }

    return 0;
}