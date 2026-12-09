/* cfgparse - unified config file parser for 2kOS
 * Usage: cfgparse <file> [key]
 * Exit codes: 0=ok, 1=file error, 2=key not found
 */
typedef unsigned long u64;
typedef long i64;
#define NULL ((void *)0)
#define SYS_READ    0
#define SYS_WRITE   1
#define SYS_OPEN    2
#define SYS_CLOSE   3
#define SYS_EXIT    60
#define O_RDONLY    0

static inline u64 syscall3(u64 n, u64 a, u64 b, u64 c) {
    u64 r;
    __asm__ volatile (
        "mov %1, %%rax\n\t"
        "mov %2, %%rdi\n\t"
        "mov %3, %%rsi\n\t"
        "mov %4, %%rdx\n\t"
        "syscall\n\t"
        "mov %%rax, %0"
        : "=r"(r)
        : "r"(n), "r"(a), "r"(b), "r"(c)
        : "rax", "rcx", "r11", "rdi", "rsi", "rdx", "memory"
    );
    return r;
}

static u64 slen(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

static void write_str(int fd, const char *s) {
    syscall3(SYS_WRITE, fd, (u64)s, slen(s));
}

static void write_char(int fd, char c) {
    syscall3(SYS_WRITE, fd, (u64)&c, 1);
}

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

static int is_comment(char c) {
    return c == '#' || c == ';';
}

static const char *trim_left(const char *s) {
    while (*s && is_space(*s)) s++;
    return s;
}

static void trim_right(char *s) {
    u64 len = slen(s);
    while (len > 0 && is_space(s[len - 1])) {
        s[len - 1] = '\0';
        len--;
    }
}

static int parse_line(const char *line, char *key, u64 keymax,
                      char *val, u64 valmax) {
    const char *p = trim_left(line);
    if (*p == '\0' || is_comment(*p)) return -1;
    
    const char *eq = NULL;
    for (const char *s = p; *s; s++) {
        if (*s == '=') { eq = s; break; }
    }
    if (!eq) return -1;
    
    u64 klen = (u64)(eq - p);
    while (klen > 0 && is_space(p[klen - 1])) klen--;
    if (klen == 0 || klen >= keymax) return -1;
    for (u64 i = 0; i < klen; i++) key[i] = p[i];
    key[klen] = '\0';
    
    const char *vstart = trim_left(eq + 1);
    char in_quote = 0;
    u64 vlen = 0;
    for (const char *s = vstart; *s && vlen < valmax - 1; s++) {
        if (*s == '"' || *s == '\'') {
            if (!in_quote) in_quote = *s;
            else if (in_quote == *s) in_quote = 0;
            continue;
        }
        if (!in_quote && is_comment(*s)) break;
        val[vlen++] = *s;
    }
    val[vlen] = '\0';
    trim_right(val);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        write_str(2, "Usage: cfgparse <file> [key]\n");
        syscall3(SYS_EXIT, 1, 0, 0);
    }
    
    const char *filepath = argv[1];
    const char *search_key = (argc >= 3) ? argv[2] : NULL;
    
    i64 fd = syscall3(SYS_OPEN, (u64)filepath, O_RDONLY, 0);
    if (fd < 0) {
        write_str(2, "cfgparse: cannot open file\n");
        syscall3(SYS_EXIT, 1, 0, 0);
    }
    
    char buf[4096];
    u64 total = 0;
    while (total < sizeof(buf) - 1) {
        i64 got = syscall3(SYS_READ, fd, (u64)(buf + total), 
                           sizeof(buf) - 1 - total);
        if (got <= 0) break;
        total += got;
    }
    syscall3(SYS_CLOSE, fd, 0, 0);
    buf[total] = '\0';
    
    char line[1024];
    char key[256];
    char val[768];
    u64 pos = 0;
    int found = 0;
    
    while (pos < total) {
        u64 i = 0;
        while (pos < total && buf[pos] != '\n' && i < sizeof(line) - 1) {
            line[i++] = buf[pos++];
        }
        line[i] = '\0';
        if (pos < total && buf[pos] == '\n') pos++;
        
        if (parse_line(line, key, sizeof(key), val, sizeof(val)) != 0)
            continue;
        
        if (search_key) {
            if (slen(key) == slen(search_key)) {
                int match = 1;
                for (u64 j = 0; j < slen(key); j++) {
                    if (key[j] != search_key[j]) { match = 0; break; }
                }
                if (match) {
                    write_str(1, val);
                    write_char(1, '\n');
                    found = 1;
                    break;
                }
            }
        } else {
            write_str(1, key);
            write_char(1, '=');
            write_str(1, val);
            write_char(1, '\n');
        }
    }
    
    if (search_key && !found) {
        syscall3(SYS_EXIT, 2, 0, 0);
    }
    syscall3(SYS_EXIT, 0, 0, 0);
    return 0;
}