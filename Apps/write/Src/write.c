/* User-space write for 2kOS.
 *
 * Usage: write <text> > <file>
 *
 * Appends <text> (space-separated) plus a trailing newline to <file>.
 * If the file is not empty, a newline is written first.
 * Identical to the kernel command `write` in Cmd/Write.c.
 *
 * Build:
 *   gcc -nostdlib -static -ffreestanding -fno-builtin \
 *       -fno-stack-protector -O2 \
 *       -o write write.c crt0.S -e _start
 */

typedef unsigned long      u64;
typedef long               i64;
typedef unsigned int       u32;
typedef int                i32;
typedef unsigned char      u8;

/* -------------------------------------------------------------------------
 * Syscall numbers.
 * ------------------------------------------------------------------------- */
#define SYS_WRITE       1
#define SYS_CLOSE       3
#define SYS_FSTAT       5
#define SYS_EXIT       60
#define SYS_OPENAT    257

/* -------------------------------------------------------------------------
 * Linux open() flags.
 * ------------------------------------------------------------------------- */
#define O_WRONLY        00000001
#define O_CREAT         00000100
#define O_APPEND        00002000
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

static inline u64 strlen_(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

static inline void err(const char *s) {
    sys_write(2, s, strlen_(s));
}

/* -------------------------------------------------------------------------
 * Minimal Linux stat (x86_64). Only st_size is used.
 * ------------------------------------------------------------------------- */
struct stat {
    u64 st_dev;
    u64 st_ino;
    u64 st_nlink;
    u32 st_mode;
    u32 st_uid;
    u32 st_gid;
    u32 __pad0;
    u64 st_rdev;
    i64 st_size;
    i64 st_blksize;
    i64 st_blocks;
    i64 st_atime;
    i64 st_atime_nsec;
    i64 st_mtime;
    i64 st_mtime_nsec;
    i64 st_ctime;
    i64 st_ctime_nsec;
    i64 __unused[3];
};

static inline int sys_fstat(int fd, struct stat *st) {
    return (int)syscall6(SYS_FSTAT, (u64)fd, (u64)st, 0,0,0,0);
}

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */
static int write_all(int fd, const char *buf, u64 len) {
    u64 done = 0;
    while (done < len) {
        i64 n = sys_write(fd, buf + done, len - done);
        if (n <= 0) return -1;
        done += (u64)n;
    }
    return 0;
}

static int str_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* -------------------------------------------------------------------------
 * write
 * ------------------------------------------------------------------------- */
int main(int argc, char **argv) {
    /* Find '>' */
    int redir = -1;
    for (int i = 1; i < argc; i++) {
        if (str_eq(argv[i], ">")) { redir = i; break; }
    }

    if (redir < 0) {
        err("write: missing '>' redirection\n");
        err("usage: write <text> > <file>\n");
        return 1;
    }
    if (redir == 1) {
        err("write: empty text\n");
        return 1;
    }
    if (redir + 1 >= argc) {
        err("write: missing file name\n");
        return 1;
    }

    const char *path = argv[redir + 1];

    int fd = sys_openat(AT_FDCWD, path,
                        O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        err("write: cannot open '");
        err(path);
        err("'\n");
        return 1;
    }

    /* If the file is not empty, write a newline first (kernel parity). */
    struct stat st;
    if (sys_fstat(fd, &st) == 0 && st.st_size > 0) {
        if (write_all(fd, "\n", 1) != 0) {
            err("write: cannot write newline\n");
            sys_close(fd);
            return 1;
        }
    }

    /* Write the text, words separated by a single space. */
    for (int i = 1; i < redir; i++) {
        u64 len = strlen_(argv[i]);
        if (write_all(fd, argv[i], len) != 0) {
            err("write: cannot write text\n");
            sys_close(fd);
            return 1;
        }
        if (i < redir - 1) {
            if (write_all(fd, " ", 1) != 0) {
                err("write: cannot write text\n");
                sys_close(fd);
                return 1;
            }
        }
    }

    sys_close(fd);
    return 0;
}