/* User-space read for 2kOS.
 *
 * Usage: read <file>
 *
 * Prints the file line by line to stdout. Each line is emitted as a
 * single write() call that includes its trailing '\n' (if present).
 * A final line that does not end with '\n' gets one appended, so the
 * shell prompt does not stick to the last line.
 *
 * Between lines we delay a few milliseconds so that kconsoleout can
 * keep up with the redraws. Without this delay a large file is dumped
 * into the console ring faster than Basecon can render it, and the
 * screen ends up showing only the last line.
 *
 * Build:
 *   gcc -nostdlib -static -ffreestanding -fno-builtin \
 *       -fno-stack-protector -O2 \
 *       -o read read.c crt0.S -e _start
 */

typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;
typedef int                i32;
typedef unsigned char      u8;

/* -------------------------------------------------------------------------
 * Syscall numbers (Linux x86_64 ABI + 2KOS extensions).
 * ------------------------------------------------------------------------- */
#define SYS_READ        0
#define SYS_WRITE       1
#define SYS_CLOSE       3
#define SYS_EXIT       60
#define SYS_OPENAT    257
#define SYS_2KOS_GETTICKS 1120

/* -------------------------------------------------------------------------
 * Linux open() flags.
 * ------------------------------------------------------------------------- */
#define O_RDONLY        00000000
#define AT_FDCWD        (-100)

/* -------------------------------------------------------------------------
 * Raw syscall.
 * ------------------------------------------------------------------------- */
static inline u64 syscall6(u64 n, u64 a, u64 b, u64 c,
                           u64 d, u64 e, u64 f) {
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

static inline i64 sys_read(int fd, void *buf, u64 count) {
    return (i64)syscall6(SYS_READ, (u64)fd, (u64)buf, count, 0,0,0);
}

static inline i64 sys_write(int fd, const void *buf, u64 count) {
    return (i64)syscall6(SYS_WRITE, (u64)fd, (u64)buf, count, 0,0,0);
}

static inline int sys_openat(int dirfd, const char *path, int flags, int mode) {
    return (int)syscall6(SYS_OPENAT, (u64)dirfd, (u64)path,
                         (u64)flags, (u64)mode, 0,0);
}

static inline int sys_close(int fd) {
    return (int)syscall6(SYS_CLOSE, (u64)fd, 0,0,0,0,0);
}

static inline u64 sys_getticks(void) {
    return syscall6(SYS_2KOS_GETTICKS, 0,0,0,0,0,0);
}

static inline u64 strlen_(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

static inline void err(const char *s) {
    sys_write(2, s, strlen_(s));
}

/* Busy-wait for the given number of microseconds.
 * Uses SYS_2KOS_GETTICKS (microseconds since boot). */
static void delay_us(u64 us) {
    if (us == 0) return;
    u64 start = sys_getticks();
    while (sys_getticks() - start < us) {
        /* spin */
    }
}

/* -------------------------------------------------------------------------
 * read
 * ------------------------------------------------------------------------- */

#define READ_CHUNK_SIZE 512

/* Maximum length of a single logical line we will buffer. */
#define LINE_BUF_SIZE 1024

/* Delay between lines, in microseconds. Tune this for your machine:
 *   - QEMU on a slow host:  50000 (50 ms)
 *   - QEMU on a fast host:  10000 (10 ms)
 *   - real hardware:            0 (0 ms — no delay needed)
 */
#define LINE_DELAY_US 20000

static char line_buf[LINE_BUF_SIZE];
static u64  line_len = 0;

/* Flush the current line buffer to stdout.
 * If the buffer does not end with '\n', append one.
 * After a successful flush, busy-wait LINE_DELAY_US so that
 * kconsoleout can render the line before we continue. */
static int flush_line(int add_newline_if_missing) {
    if (line_len == 0) return 0;

    int ends_with_nl = (line_buf[line_len - 1] == '\n');

    i64 w = sys_write(1, line_buf, line_len);
    if (w != (i64)line_len) return -1;

    if (add_newline_if_missing && !ends_with_nl) {
        i64 w2 = sys_write(1, "\n", 1);
        if (w2 != 1) return -1;
    }

    line_len = 0;

    /* Give the console thread time to read and render this line. */
    delay_us(LINE_DELAY_US);
    return 0;
}

/* Append N bytes to the line buffer, flushing complete lines.
 * Returns 0 on success, -1 on error. */
static int feed_bytes(const char *src, u64 n) {
    u64 i = 0;
    while (i < n) {
        if (line_len >= LINE_BUF_SIZE) {
            if (flush_line(1) != 0) return -1;
        }

        while (i < n && line_len < LINE_BUF_SIZE) {
            char c = src[i++];
	    if (c == '\r') continue;
            line_buf[line_len++] = c;
            if (c == '\n') {
                if (flush_line(0) != 0) return -1;
                break;
            }
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        err("usage: read <file>\n");
        return 1;
    }
    if (argc > 2) {
        err("read: too many arguments\n");
        return 1;
    }

    const char *path = argv[1];

    int fd = sys_openat(AT_FDCWD, path, O_RDONLY, 0);
    if (fd < 0) {
        err("read: cannot open '");
        err(path);
        err("'\n");
        return 1;
    }

    char chunk[READ_CHUNK_SIZE];
    u64 total = 0;

    for (;;) {
        i64 n = sys_read(fd, chunk, READ_CHUNK_SIZE);
        if (n < 0) {
            err("read: I/O error\n");
            sys_close(fd);
            return 1;
        }
        if (n == 0) break;   /* EOF */

        if (feed_bytes(chunk, (u64)n) != 0) {
            err("read: write error\n");
            sys_close(fd);
            return 1;
        }
        total += (u64)n;
    }

    if (flush_line(1) != 0) {
        err("read: write error\n");
        sys_close(fd);
        return 1;
    }

    if (total == 0) {
        sys_write(1, "\n", 1);
    }

    sys_close(fd);
    return 0;
}