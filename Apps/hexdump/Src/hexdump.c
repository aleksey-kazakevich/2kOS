/* User-space hexdump. Raw syscalls only. No kernel headers.
 *
 * gcc -nostdlib -static -ffreestanding -fno-stack-protector \
 *     -O2 -o ../hexdump crt0.S hexdump.c -e _start
 *
 * usage: hexdump <file> [offset] [length]
 *   offset  decimal or 0xHEX  (default 0)
 *   length  decimal or 0xHEX  (default 256, max 65536)
 */

typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;

#define NULL ((void *)0)

#define SYS_READ    0
#define SYS_WRITE   1
#define SYS_OPEN    2
#define SYS_CLOSE   3
#define SYS_LSEEK   8
#define SYS_EXIT    60

#define O_RDONLY    00000000

#define LINE_BYTES  16
#define MAX_LEN     65536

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

/* Numeric output helpers. */
static void put_hex8(u32 v) {
    char b[2];
    b[0] = "0123456789ABCDEF"[(v >> 4) & 0xF];
    b[1] = "0123456789ABCDEF"[v & 0xF];
    syscall6(SYS_WRITE, 1, (u64)b, 2, 0,0,0);
}
static void put_hex64(u64 v) {
    char b[16];
    for (int i = 15; i >= 0; i--) {
        b[i] = "0123456789ABCDEF"[v & 0xF];
        v >>= 4;
    }
    syscall6(SYS_WRITE, 1, (u64)b, 16, 0,0,0);
}
static void put_addr(u64 v) {
    char b[16];
    for (int i = 15; i >= 0; i--) {
        b[i] = "0123456789ABCDEF"[v & 0xF];
        v >>= 4;
    }
    /* Last 8 hex digits = 32 bits, enough for current volumes. */
    syscall6(SYS_WRITE, 1, (u64)(b + 8), 8, 0,0,0);
}
static void put_dec(u64 v) {
    char b[24]; int i = 0;
    if (v == 0) b[i++] = '0';
    else {
        char t[24]; int j = 0;
        while (v) { t[j++] = '0' + (v % 10); v /= 10; }
        while (j) b[i++] = t[--j];
    }
    syscall6(SYS_WRITE, 1, (u64)b, (u64)i, 0,0,0);
}

/* Parse decimal or 0xHEX. */
static u64 parse_num(const char *s) {
    if (!s) return 0;
    u64 v = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        while (*s) {
            char c = *s++;
            u32 d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else break;
            v = (v << 4) | d;
        }
    } else {
        while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    }
    return v;
}

static void put_ascii(u32 v) {
    char c;
    c = (v >= 0x20 && v <= 0x7E) ? (char)v : '.';
    syscall6(SYS_WRITE, 1, (u64)&c, 1, 0,0,0);
}

static void err(const char *prefix, const char *s, i64 code) {
    w2("hexdump: ");
    if (prefix) w2(prefix);
    if (s) w2(s);
    if (code != 0) { w2(" ("); w2("-"); put_dec((u64)(-code)); w2(")"); }
    w2("\n");
}

int main(int argc, char **argv) {
    if (argc < 2) {
        w2("Usage: hexdump <file> [offset] [length]\n"
           "  offset  decimal or 0xHEX (default: 0)\n"
           "  length  decimal or 0xHEX (default: 256, max 65536)\n");
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }

    const char *path   = argv[1];
    u64 offset         = (argc >= 3) ? parse_num(argv[2]) : 0;
    u64 length         = (argc >= 4) ? parse_num(argv[3]) : 256;
    if (length == 0 || length > MAX_LEN) length = MAX_LEN;

    i64 fd = (i64)syscall6(SYS_OPEN, (u64)path, O_RDONLY, 0, 0,0,0);
    if (fd < 0) {
        err("cannot open '", path, fd);
        syscall6(SYS_EXIT, 1, 0,0,0,0,0);
    }

    /* Seek to offset. */
    if (offset > 0) {
        i64 r = (i64)syscall6(SYS_LSEEK, (u64)fd, offset, 0, 0,0,0);
        if (r < 0) {
            err("lseek failed", NULL, r);
            syscall6(SYS_CLOSE, (u64)fd, 0,0,0,0,0);
            syscall6(SYS_EXIT, 1, 0,0,0,0,0);
        }
    }

    w1("--- ");
    w1(path);
    w1(": showing 0x");
    put_hex64(offset);
    w1("..0x");
    put_hex64(offset + length);
    w1(" ---\n\n");

    unsigned char buf[LINE_BYTES];
    u64 pos = offset;
    u64 remaining = length;

    while (remaining > 0) {
        u32 want = LINE_BYTES;
        if (want > remaining) want = (u32)remaining;

        i64 got = (i64)syscall6(SYS_READ, (u64)fd, (u64)buf, want, 0,0,0);
        if (got < 0) {
            err("read failed", NULL, got);
            break;
        }
        if (got == 0) break;

        /* Address */
        put_addr(pos);
        w1("  ");

        /* Hex bytes */
        for (u32 i = 0; i < LINE_BYTES; i++) {
            if (i < (u32)got) put_hex8(buf[i]);
            else { w1("  "); }
            if (i == 7) w1(" ");
            if (i != LINE_BYTES - 1) w1(" ");
        }

        w1("  |");

        /* ASCII */
        for (u32 i = 0; i < (u32)got; i++) put_ascii(buf[i]);

        w1("|\n");

        pos       += (u64)got;
        remaining -= (u64)got;
        if ((u32)got < want) break;
    }

    w1("\n");
    syscall6(SYS_CLOSE, (u64)fd, 0,0,0,0,0);
    return 0;
}