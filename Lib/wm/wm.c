#include "wm.h"

/* ============================================================================
* Syscall numbers
* ========================================================================== */
#define SYS_WRITE           1
#define SYS_CLOSE           3
#define SYS_OPEN            2
#define SYS_MMAP            9
#define SYS_MUNMAP         11
#define SYS_FTRUNCATE      77
#define SYS_EXIT           60
#define SYS_GETPID         39
#define SYS_UNLINK         87
#define SYS_GETTICKS     1120
#define SYS_2KOS_GDL     1140

/* ============================================================================
* GDL commands
* ========================================================================== */
#define GDL_CMD_LAYER_FILL_RECT   30
#define GDL_CMD_LAYER_DRAW_STRING 31

/* ============================================================================
* Linux flags
* ========================================================================== */
#define O_CREAT      0100
#define O_RDWR       02
#define O_TRUNC      01000

#define PROT_READ    0x1
#define PROT_WRITE   0x2
#define MAP_SHARED   0x01

/* ============================================================================
* WM queue header (SPSC ring buffer)
* ========================================================================== */
#define WM_QUEUE_SLOTS  256
#define WM_QUEUE_MAGIC  0x574D5131u

typedef struct {
    u32     magic;
    u32     write_pos;
    u32     read_pos;
    u32     capacity;
    u32     _pad;
    wm_msg  messages[WM_QUEUE_SLOTS];
} wm_queue;

/* ============================================================================
* WM control registry
* ========================================================================== */
#define WM_CTRL_MAGIC   0x574D4331u
#define WM_MAX_WINDOWS  64

#define WM_SLOT_FREE     0
#define WM_SLOT_WAITING  1
#define WM_SLOT_ACTIVE   2

typedef struct {
    u64     hwnd;
    u32     pid;
    u32     state;
    i32     x, y;
    u32     w, h;
    u32     zindex;
    u32     flags;
    char    title[64];
    char    queue_shm[64];
    char    post_shm[64];
} wm_ctrl_slot;

typedef struct {
    u32             magic;
    u32             version;
    u32             slot_count;
    u32             next_hwnd;
    wm_ctrl_slot    slots[WM_MAX_WINDOWS];
} wm_ctrl;

/* ============================================================================
* Syscall wrappers
* ========================================================================== */
static inline u64 sc6(u64 n, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
    u64 r;
    register u64 r10 __asm__("r10") = d;
    register u64 r8  __asm__("r8")  = e;
    register u64 r9  __asm__("r9")  = f;
    __asm__ volatile(
        "syscall"
        : "=a"(r)
        : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
        : "rcx", "r11", "memory"
    );
    return r;
}
#define sc3(n,a,b,c) sc6(n,a,b,c,0,0,0)
#define sc1(n,a)     sc6(n,a,0,0,0,0,0)
#define sc0(n)       sc6(n,0,0,0,0,0,0)

/* ============================================================================
* Global state
* ========================================================================== */
static wm_ctrl *g_ctrl = NULL;
static wm_queue *g_queue = NULL;
static u64 g_hwnd = 0;
static u32 g_layer_id = 0;
static u32 g_win_w = 0, g_win_h = 0;

/* ============================================================================
* Queue helpers
* ========================================================================== */
static inline u32 wm_queue_next_pos(u32 pos) {
    return (pos + 1) % WM_QUEUE_SLOTS;
}

static inline BOOL wm_queue_push(wm_queue *q, const wm_msg *m) {
    u32 w = __atomic_load_n(&q->write_pos, __ATOMIC_RELAXED);
    u32 r = __atomic_load_n(&q->read_pos,  __ATOMIC_ACQUIRE);
    u32 next_w = wm_queue_next_pos(w);
    if (next_w == r) return FALSE;
    q->messages[w] = *m;
    __atomic_store_n(&q->write_pos, next_w, __ATOMIC_RELEASE);
    return TRUE;
}

static inline BOOL wm_queue_pop(wm_queue *q, wm_msg *out) {
    u32 r = __atomic_load_n(&q->read_pos,  __ATOMIC_RELAXED);
    u32 w = __atomic_load_n(&q->write_pos, __ATOMIC_ACQUIRE);
    if (r == w) return FALSE;
    *out = q->messages[r];
    __atomic_store_n(&q->read_pos, wm_queue_next_pos(r), __ATOMIC_RELEASE);
    return TRUE;
}

/* ============================================================================
* Syscall helpers
* ========================================================================== */
static i64 do_open(const char *path, u32 flags, u32 mode) {
    return (i64)sc3(SYS_OPEN, (u64)path, (u64)flags, (u64)mode);
}

static i64 do_ftruncate(i64 fd, u64 len) {
    return (i64)sc3(SYS_FTRUNCATE, (u64)fd, len, 0);
}

static u64 do_mmap(u64 addr, u64 len, u64 prot, u64 flags, i64 fd, u64 off) {
    return sc6(SYS_MMAP, addr, len, prot, flags, (u64)fd, off);
}

static i64 do_munmap(u64 addr, u64 len) {
    return (i64)sc3(SYS_MUNMAP, addr, len, 0);
}

static i64 do_close(i64 fd) {
    return (i64)sc1(SYS_CLOSE, (u64)fd);
}

static u32 do_getpid(void) {
    return (u32)sc0(SYS_GETPID);
}

static i64 do_unlink(const char *path) {
    return (i64)sc3(SYS_UNLINK, (u64)path, 0, 0);
}

/* ============================================================================
* Utilities
* ========================================================================== */
static u64 str_len(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

void wm_print(const char *s) {
    sc3(SYS_WRITE, 1, (u64)s, str_len(s));
}

void wm_print_num(u64 v) {
    char buf[24];
    int i = 0;
    if (v == 0) { buf[i++] = '0'; }
    else {
        char t[24]; int k = 0;
        while (v) { t[k++] = '0' + (v % 10); v /= 10; }
        while (k) buf[i++] = t[--k];
    }
    buf[i] = '\0';
    sc3(SYS_WRITE, 1, (u64)buf, i);
}

u64 wm_get_ticks(void) {
    return sc0(SYS_GETTICKS);
}

void wm_sleep_ms(u32 ms) {
    if (ms == 0) return;
    u64 start = wm_get_ticks();
    u64 need = (u64)ms * 1000;
    while (wm_get_ticks() - start < need) {
        for (volatile int i = 0; i < 1000; i++) {}
    }
}

/* ============================================================================
* SHM helpers
* ========================================================================== */
static void build_queue_name(char *out, u32 max, const char *prefix,
                             u32 pid, u64 hwnd) {
    u32 i = 0;
    while (prefix[i] && i + 1 < max) { out[i] = prefix[i]; i++; }
    out[i++] = '_';
    {
        char t[16]; int k = 0; u32 v = pid;
        if (v == 0) t[k++] = '0';
        else { while (v) { t[k++] = '0' + v % 10; v /= 10; }
               while (k) { out[i++] = t[--k]; } }
    }
    out[i++] = '_';
    {
        char t[32]; int k = 0; u64 v = hwnd;
        if (v == 0) t[k++] = '0';
        else { while (v) { t[k++] = '0' + (v % 10); v /= 10; }
               while (k) { out[i++] = t[--k]; } }
    }
    out[i] = '\0';
}

static wm_queue *create_queue_shm(const char *name) {
    i64 fd = do_open(name, O_CREAT | O_RDWR | O_TRUNC, 0666);
    if (fd < 0) return NULL;
    do_ftruncate(fd, sizeof(wm_queue));
    u64 addr = do_mmap(0, sizeof(wm_queue), PROT_READ | PROT_WRITE,
                       MAP_SHARED, fd, 0);
    do_close(fd);
    if (addr > 0x00007FFFFFFFFFFFULL) return NULL;

    wm_queue *q = (wm_queue *)addr;
    if (q->magic != WM_QUEUE_MAGIC) {
        q->magic = WM_QUEUE_MAGIC;
        q->write_pos = 0;
        q->read_pos = 0;
        q->capacity = WM_QUEUE_SLOTS;
    }
    return q;
}

/* ============================================================================
* GDL wrappers
* ========================================================================== */
void wm_fill_rect(i32 x, i32 y, u32 w, u32 h, u32 argb) {
    if (g_layer_id == 0) return;
    u64 pos = ((u64)(u32)y << 16) | (u32)(u16)x;
    u64 size = ((u64)(u32)h << 16) | (u32)(u16)w;
    sc6(SYS_2KOS_GDL, GDL_CMD_LAYER_FILL_RECT,
        (u64)g_layer_id, pos, size, (u64)argb, 0);
}

void wm_draw_string(i32 x, i32 y, const char *s, u32 fg, u32 bg) {
    if (g_layer_id == 0) return;
    u64 pos = ((u64)(u32)y << 16) | (u32)(u16)x;
    sc6(SYS_2KOS_GDL, GDL_CMD_LAYER_DRAW_STRING,
        (u64)g_layer_id, pos, (u64)fg, (u64)bg, (u64)s);
}

void wm_clear(u32 argb) {
    if (g_layer_id == 0) return;
    wm_fill_rect(0, 0, g_win_w, g_win_h, argb);
}

/* ============================================================================
* Window info
* ========================================================================== */
u32 wm_get_layer(void) {
    return g_layer_id;
}

u32 wm_get_width(void) {
    return g_win_w;
}

u32 wm_get_height(void) {
    return g_win_h;
}

u64 wm_get_hwnd(void) {
    return g_hwnd;
}

/* ============================================================================
* Init / Quit
* ========================================================================== */
u64 wm_init(i32 x, i32 y, u32 w, u32 h, const char *title) {
    /* Connect to WM control shm */
    i64 fd = do_open("/Device/Shm/wm_ctrl", O_CREAT | O_RDWR, 0666);
    if (fd < 0) {
        wm_print("wm: cannot open wm_ctrl\n");
        return 0;
    }
    do_ftruncate(fd, sizeof(wm_ctrl));
    u64 addr = do_mmap(0, sizeof(wm_ctrl), PROT_READ | PROT_WRITE,
                       MAP_SHARED, fd, 0);
    do_close(fd);
    if (addr > 0x00007FFFFFFFFFFFULL) return 0;

    g_ctrl = (wm_ctrl *)addr;
    if (g_ctrl->magic != WM_CTRL_MAGIC) {
        g_ctrl->magic = WM_CTRL_MAGIC;
        g_ctrl->version = 1;
        g_ctrl->slot_count = WM_MAX_WINDOWS;
        g_ctrl->next_hwnd = 1;
        u32 i;
        for (i = 0; i < WM_MAX_WINDOWS; i++) {
            g_ctrl->slots[i].state = WM_SLOT_FREE;
            g_ctrl->slots[i].hwnd = 0;
        }
    }

    /* Find free slot */
    u32 pid = do_getpid();
    u32 i;
    for (i = 0; i < WM_MAX_WINDOWS; i++) {
        if (g_ctrl->slots[i].state == WM_SLOT_FREE) break;
    }
    if (i >= WM_MAX_WINDOWS) {
        wm_print("wm: no free slots\n");
        do_munmap(addr, sizeof(wm_ctrl));
        return 0;
    }

    wm_ctrl_slot *s = &g_ctrl->slots[i];
    g_hwnd = __sync_fetch_and_add(&g_ctrl->next_hwnd, 1);

    char queue_name[64], post_name[64];
    build_queue_name(queue_name, sizeof(queue_name), "/Device/Shm/wm_q", pid, g_hwnd);
    build_queue_name(post_name,  sizeof(post_name),  "/Device/Shm/wm_p", pid, g_hwnd);

    wm_queue *q = create_queue_shm(queue_name);
    if (!q) {
        wm_print("wm: cannot create queue shm\n");
        do_munmap(addr, sizeof(wm_ctrl));
        return 0;
    }
    wm_queue *p = create_queue_shm(post_name);
    if (!p) {
        wm_print("wm: cannot create post shm\n");
        do_munmap((u64)q, sizeof(wm_queue));
        do_unlink(queue_name);
        do_munmap(addr, sizeof(wm_ctrl));
        return 0;
    }

    s->pid = pid;
    s->hwnd = g_hwnd;
    s->x = x; s->y = y;
    s->w = w; s->h = h;
    s->zindex = 0;
    s->flags = 0;
    {
        u32 j = 0;
        while (title && title[j] && j < 63) { s->title[j] = title[j]; j++; }
        s->title[j] = '\0';
    }
    {
        u32 j = 0;
        while (queue_name[j] && j < 63) { s->queue_shm[j] = queue_name[j]; j++; }
        s->queue_shm[j] = '\0';
    }
    {
        u32 j = 0;
        while (post_name[j] && j < 63) { s->post_shm[j] = post_name[j]; j++; }
        s->post_shm[j] = '\0';
    }
    __atomic_store_n(&s->state, WM_SLOT_WAITING, __ATOMIC_RELEASE);

    /* Wait for WM to activate */
    u64 deadline = wm_get_ticks() + 3000000;
    while (wm_get_ticks() < deadline) {
        u32 st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
        if (st == WM_SLOT_ACTIVE) {
            g_queue = q;
            g_win_w = w;
            g_win_h = h;
            do_munmap((u64)p, sizeof(wm_queue));
            return g_hwnd;
        }
        if (st == WM_SLOT_FREE) {
            wm_print("wm: window rejected\n");
            do_munmap((u64)q, sizeof(wm_queue));
            do_munmap((u64)p, sizeof(wm_queue));
            do_unlink(queue_name);
            do_unlink(post_name);
            do_munmap(addr, sizeof(wm_ctrl));
            return 0;
        }
        wm_sleep_ms(10);
    }

    wm_print("wm: create timeout\n");
    s->state = WM_SLOT_FREE;
    s->hwnd = 0;
    do_munmap((u64)q, sizeof(wm_queue));
    do_munmap((u64)p, sizeof(wm_queue));
    do_unlink(queue_name);
    do_unlink(post_name);
    do_munmap(addr, sizeof(wm_ctrl));
    return 0;
}

void wm_quit(void) {
    if (g_hwnd != 0 && g_ctrl) {
        u32 i;
        for (i = 0; i < WM_MAX_WINDOWS; i++) {
            if (g_ctrl->slots[i].hwnd == g_hwnd && g_ctrl->slots[i].state != WM_SLOT_FREE) {
                char qn[64], pn[64];
                u32 j;
                for (j = 0; j < 63 && g_ctrl->slots[i].queue_shm[j]; j++) qn[j] = g_ctrl->slots[i].queue_shm[j];
                qn[j] = '\0';
                for (j = 0; j < 63 && g_ctrl->slots[i].post_shm[j]; j++) pn[j] = g_ctrl->slots[i].post_shm[j];
                pn[j] = '\0';

                g_ctrl->slots[i].state = WM_SLOT_FREE;
                g_ctrl->slots[i].hwnd = 0;
                do_unlink(qn);
                do_unlink(pn);
                break;
            }
        }
    }
    if (g_queue) {
        do_munmap((u64)g_queue, sizeof(wm_queue));
        g_queue = NULL;
    }
    if (g_ctrl) {
        do_munmap((u64)g_ctrl, sizeof(wm_ctrl));
        g_ctrl = NULL;
    }
    g_hwnd = 0;
    g_layer_id = 0;
}

/* ============================================================================
* Message loop
* ========================================================================== */
BOOL wm_get_message(wm_msg *out) {
    if (!g_queue) return FALSE;
    while (!wm_queue_pop(g_queue, out)) {
        wm_sleep_ms(16);
    }
    if (out->msg == WM_CREATE) {
        g_layer_id = (u32)out->wparam;
    }
    if (out->msg == WM_SIZE) {
        g_win_w = (u32)(out->wparam & 0xFFFFFFFF);
        g_win_h = (u32)((out->wparam >> 32) & 0xFFFFFFFF);
    }
    return TRUE;
}

BOOL wm_peek_message(wm_msg *out) {
    if (!g_queue) return FALSE;
    BOOL got = wm_queue_pop(g_queue, out);
    if (got && out->msg == WM_CREATE) {
        g_layer_id = (u32)out->wparam;
    }
    return got;
}

void wm_post_message(u64 target_hwnd, u32 msg, u64 wparam, i64 lparam) {
    if (!g_ctrl) return;
    u32 i;
    for (i = 0; i < WM_MAX_WINDOWS; i++) {
        if (g_ctrl->slots[i].hwnd == target_hwnd && g_ctrl->slots[i].state == WM_SLOT_ACTIVE) {
            i64 fd = do_open(g_ctrl->slots[i].post_shm, O_RDWR, 0);
            if (fd >= 0) {
                u64 paddr = do_mmap(0, sizeof(wm_queue), PROT_READ | PROT_WRITE,
                                   MAP_SHARED, fd, 0);
                do_close(fd);
                if (paddr <= 0x00007FFFFFFFFFFFULL) {
                    wm_queue *p = (wm_queue *)paddr;
                    if (p->magic == WM_QUEUE_MAGIC) {
                        wm_msg m;
                        m.hwnd  = target_hwnd;
                        m.msg   = msg;
                        m.wparam = wparam;
                        m.lparam = lparam;
                        m.time  = wm_get_ticks();
                        wm_queue_push(p, &m);
                    }
                    do_munmap(paddr, sizeof(wm_queue));
                }
            }
            break;
        }
    }
}