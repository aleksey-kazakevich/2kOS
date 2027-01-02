#pragma once

#include "2kwm.h"

/* ============================================================================
* Message types (Win32-compatible)
* ========================================================================== */
#define WM_NULL             0x0000
#define WM_CREATE           0x0001
#define WM_DESTROY          0x0002
#define WM_MOVE             0x0003
#define WM_SIZE             0x0005
#define WM_ACTIVATE         0x0006
#define WM_PAINT            0x000F
#define WM_CLOSE            0x0010
#define WM_QUIT             0x0012
#define WM_MINIMIZE         0x0013
#define WM_MAXIMIZE         0x0014
#define WM_RESTORE          0x0015

#define WM_KEYDOWN          0x0100
#define WM_KEYUP            0x0101
#define WM_CHAR             0x0102

#define WM_MOUSEMOVE        0x0200
#define WM_LBUTTONDOWN      0x0201
#define WM_LBUTTONUP        0x0202
#define WM_RBUTTONDOWN      0x0204
#define WM_RBUTTONUP        0x0205

#define WM_USER             0x0400

/* ============================================================================
* Message structure
* ========================================================================== */
typedef struct {
    u64     hwnd;
    u32     msg;
    u32     _pad;
    u64     wparam;     /* e.g. layer_id in WM_CREATE */
    i64     lparam;     /* e.g. packed x/y */
    u64     time;
} wm_msg;

/* ============================================================================
* Queue header — SPSC ring buffer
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
* Window registry (/Device/Shm/wm_ctrl)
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

typedef struct {
    u64      hwnd;
    wm_queue *queue;
    wm_queue *post;
    u64      queue_addr;
    u64      post_addr;
    BOOL     active;
} wm_client_state;

/* ============================================================================
* Queue helpers (lock-free SPSC)
* ========================================================================== */
static inline u32 wm_queue_next_pos(u32 pos) {
    return (pos + 1) % WM_QUEUE_SLOTS;
}

static inline u32 wm_queue_count(wm_queue *q) {
    u32 w = __atomic_load_n(&q->write_pos, __ATOMIC_ACQUIRE);
    u32 r = __atomic_load_n(&q->read_pos,  __ATOMIC_ACQUIRE);
    return (w - r) % WM_QUEUE_SLOTS;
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
* Client API (wm_client.c)
* ========================================================================== */
i64  wm_connect(void);
void wm_disconnect(i64 ctrl_fd);
u64  wm_create_window(i64 ctrl_fd, i32 x, i32 y, u32 w, u32 h, const char *title);
void wm_destroy_window(i64 ctrl_fd, u64 hwnd);
BOOL wm_get_message(u64 hwnd, wm_msg *out);
BOOL wm_peek_message(u64 hwnd, wm_msg *out);
void wm_post_message(u64 target_hwnd, u32 msg, u64 wparam, i64 lparam);
u64  wm_get_ticks(void);
void wm_sleep_ms(u32 ms);