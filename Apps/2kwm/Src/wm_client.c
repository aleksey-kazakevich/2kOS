#include <wm_msg.h>
#include <2kwm.h>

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

/* ---- ticks / sleep ---- */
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

/* ---- helpers: build shm names ---- */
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

static wm_queue *open_queue_shm(const char *name) {
    i64 fd = do_open(name, O_RDWR, 0);
    if (fd < 0) return NULL;
    u64 addr = do_mmap(0, sizeof(wm_queue), PROT_READ | PROT_WRITE,
                       MAP_SHARED, fd, 0);
    do_close(fd);
    if (addr > 0x00007FFFFFFFFFFFULL) return NULL;

    wm_queue *q = (wm_queue *)addr;
    if (q->magic != WM_QUEUE_MAGIC) {
        do_munmap(addr, sizeof(wm_queue));
        return NULL;
    }
    return q;
}

/* ---- connect / disconnect ---- */
i64 wm_connect(void) {
    i64 fd = do_open("/Device/Shm/wm_ctrl", O_CREAT | O_RDWR, 0666);
    if (fd < 0) {
        w1("wm: cannot open wm_ctrl\n");
        return -1;
    }
    do_ftruncate(fd, sizeof(wm_ctrl));
    u64 addr = do_mmap(0, sizeof(wm_ctrl), PROT_READ | PROT_WRITE,
                       MAP_SHARED, fd, 0);
    do_close(fd);
    if (addr > 0x00007FFFFFFFFFFFULL) return -1;

    wm_ctrl *h = (wm_ctrl *)addr;
    if (h->magic != WM_CTRL_MAGIC) {
        h->magic = WM_CTRL_MAGIC;
        h->version = 1;
        h->slot_count = WM_MAX_WINDOWS;
        h->next_hwnd = 1;
        u32 i;
        for (i = 0; i < WM_MAX_WINDOWS; i++) {
            h->slots[i].state = WM_SLOT_FREE;
            h->slots[i].hwnd = 0;
        }
    }
    return (i64)addr;
}

void wm_disconnect(i64 ctrl_fd) {
    if (ctrl_fd > 0) do_munmap((u64)ctrl_fd, sizeof(wm_ctrl));
}

u64 wm_create_window(i64 ctrl_fd, i32 x, i32 y, u32 w, u32 h,
                     const char *title) {
    wm_ctrl *ctrl = (wm_ctrl *)ctrl_fd;
    if (!ctrl || ctrl->magic != WM_CTRL_MAGIC) return 0;

    u32 pid = do_getpid();

    u32 i;
    for (i = 0; i < WM_MAX_WINDOWS; i++) {
        if (ctrl->slots[i].state == WM_SLOT_FREE) break;
    }
    if (i >= WM_MAX_WINDOWS) {
        w1("wm: no free slots\n");
        return 0;
    }

    wm_ctrl_slot *s = &ctrl->slots[i];

    u64 hwnd = __sync_fetch_and_add(&ctrl->next_hwnd, 1);

    char queue_name[64], post_name[64];
    build_queue_name(queue_name, sizeof(queue_name), "/Device/Shm/wm_q", pid, hwnd);
    build_queue_name(post_name,  sizeof(post_name),  "/Device/Shm/wm_p", pid, hwnd);

    wm_queue *q = create_queue_shm(queue_name);
    if (!q) {
        w1("wm: cannot create queue shm\n");
        return 0;
    }
    wm_queue *p = create_queue_shm(post_name);
    if (!p) {
        w1("wm: cannot create post shm\n");
        do_munmap((u64)q, sizeof(wm_queue));
        do_unlink(queue_name);
        return 0;
    }

    s->pid = pid;
    s->hwnd = hwnd;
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

    u64 deadline = wm_get_ticks() + 3000000;
    while (wm_get_ticks() < deadline) {
        u32 st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
        if (st == WM_SLOT_ACTIVE) {
            do_munmap((u64)q, sizeof(wm_queue));
            do_munmap((u64)p, sizeof(wm_queue));
            return hwnd;
        }
        if (st == WM_SLOT_FREE) {
            w1("wm: window rejected\n");
            do_munmap((u64)q, sizeof(wm_queue));
            do_munmap((u64)p, sizeof(wm_queue));
            do_unlink(queue_name);
            do_unlink(post_name);
            return 0;
        }
        wm_sleep_ms(10);
    }

    w1("wm: create timeout\n");
    s->state = WM_SLOT_FREE;
    s->hwnd = 0;
    do_munmap((u64)q, sizeof(wm_queue));
    do_munmap((u64)p, sizeof(wm_queue));
    do_unlink(queue_name);
    do_unlink(post_name);
    return 0;
}

void wm_destroy_window(i64 ctrl_fd, u64 hwnd) {
    wm_ctrl *h = (wm_ctrl *)ctrl_fd;
    if (!h || h->magic != WM_CTRL_MAGIC) return;
    u32 i;
    for (i = 0; i < WM_MAX_WINDOWS; i++) {
        if (h->slots[i].hwnd == hwnd && h->slots[i].state != WM_SLOT_FREE) {
            char qn[64], pn[64];
            u32 j;
            for (j = 0; j < 63 && h->slots[i].queue_shm[j]; j++) qn[j] = h->slots[i].queue_shm[j];
            qn[j] = '\0';
            for (j = 0; j < 63 && h->slots[i].post_shm[j]; j++) pn[j] = h->slots[i].post_shm[j];
            pn[j] = '\0';

            h->slots[i].state = WM_SLOT_FREE;
            h->slots[i].hwnd = 0;
            do_unlink(qn);
            do_unlink(pn);
            break;
        }
    }
}

/* ---- message loop ---- */
static wm_queue *g_my_queue = NULL;

static void ensure_my_queue(u64 hwnd) {
    if (g_my_queue) return;
    wm_ctrl *h = (wm_ctrl *)g_ctrl_handle;
    if (!h) return;
    u32 i;
    for (i = 0; i < WM_MAX_WINDOWS; i++) {
        if (h->slots[i].hwnd == hwnd && h->slots[i].state == WM_SLOT_ACTIVE) {
            g_my_queue = open_queue_shm(h->slots[i].queue_shm);
            break;
        }
    }
}

BOOL wm_get_message(u64 hwnd, wm_msg *out) {
    ensure_my_queue(hwnd);
    if (!g_my_queue) return FALSE;
    while (!wm_queue_pop(g_my_queue, out)) {
        wm_sleep_ms(16);
    }
    return TRUE;
}

BOOL wm_peek_message(u64 hwnd, wm_msg *out) {
    ensure_my_queue(hwnd);
    if (!g_my_queue) return FALSE;
    return wm_queue_pop(g_my_queue, out);
}

void wm_post_message(u64 target_hwnd, u32 msg, u64 wparam, i64 lparam) {
    wm_ctrl *h = (wm_ctrl *)g_ctrl_handle;
    if (!h) return;
    u32 i;
    for (i = 0; i < WM_MAX_WINDOWS; i++) {
        if (h->slots[i].hwnd == target_hwnd && h->slots[i].state == WM_SLOT_ACTIVE) {
            wm_queue *q = open_queue_shm(h->slots[i].post_shm);
            if (q) {
                wm_msg m;
                m.hwnd  = target_hwnd;
                m.msg   = msg;
                m.wparam = wparam;
                m.lparam = lparam;
                m.time  = wm_get_ticks();
                wm_queue_push(q, &m);
                do_munmap((u64)q, sizeof(wm_queue));
            }
            break;
        }
    }
}