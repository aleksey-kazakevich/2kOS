#pragma once

/* ============================================================================
* Типы
* ========================================================================== */
typedef unsigned long       u64;
typedef long                i64;
typedef unsigned int        u32;
typedef int                 i32;
typedef unsigned short      u16;
typedef short               i16;
typedef unsigned char       u8;
typedef char                i8;
typedef int                 BOOL;
#define TRUE  1
#define FALSE 0
#define NULL  ((void *)0)

extern i64 g_ctrl_handle;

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
#define SYS_FORK           57
#define SYS_GETPID         39
#define SYS_UNLINK         87
#define SYS_GETTICKS     1120
#define SYS_2KOS_KOBJ_OPEN  1100
#define SYS_2KOS_KOBJ_CLOSE 1101
#define SYS_2KOS_KOBJ_READ  1102
#define SYS_2KOS_KOBJ_WRITE 1103
#define SYS_2KOS_GDL        1140
#define SYS_2KOS_BASECON_SHUTDOWN 1142

/* GDL sub-commands */
#define GDL_CMD_GET_INFO        0
#define GDL_CMD_FILL_RECT       1
#define GDL_CMD_DRAW_RECT       2
#define GDL_CMD_DRAW_STRING     3
#define GDL_CMD_CLEAR           5
#define GDL_CMD_PRESENT         6
#define GDL_CMD_CREATE_LAYER   20
#define GDL_CMD_DESTROY_LAYER  21
#define GDL_CMD_SET_LAYER_POS  22
#define GDL_CMD_SET_LAYER_VIS  23
#define GDL_CMD_SET_LAYER_SIZE 24
#define GDL_CMD_LAYER_FILL     25
#define GDL_CMD_LAYER_PRESENT  29
#define GDL_CMD_LAYER_FILL_RECT   30
#define GDL_CMD_LAYER_DRAW_STRING 31

/* KObj access */
#define KOBJ_ACCESS_READ   1
#define KOBJ_ACCESS_WRITE  2
#define KOBJ_ACCESS_BOTH   3

/* Linux open flags */
#define O_CREAT      0100
#define O_RDWR       02
#define O_TRUNC      01000

/* mmap flags */
#define PROT_READ    0x1
#define PROT_WRITE   0x2
#define MAP_SHARED   0x01

/* PS/2 scancodes */
#define SCAN_ESC    0x01

/* Win95 colors (ARGB) */
#define WIN95_BTNFACE     0xFFC0C0C0
#define WIN95_BTNHILIGHT  0xFFFFFFFF
#define WIN95_BTNSHADOW   0xFF808080
#define WIN95_BTNDARK     0xFF404040
#define WIN95_BTNTEXT     0xFF000000
#define WIN95_WINDOW      0xFFFFFFFF
#define WIN95_HIGHLIGHT   0xFF000080
#define WIN95_HILIGHTTEXT 0xFFFFFFFF

/* Window chrome metrics */
#define WIN_TITLE_H       20
#define WIN_BORDER        2
#define WIN_BTN_W         16
#define WIN_BTN_H         14
#define WIN_BTN_GAP       2
#define WIN_BTN_RIGHT_M   4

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
* Input structures (must match kernel KObjMouseState / KObjKeyboardState)
* ========================================================================== */
typedef struct {
    i32  x, y;
    BOOL left, right, middle, btn4, btn5;
    u32  screen_w, screen_h;
    u64  update_count;
} MouseState;

typedef struct {
    u8  scancodes[16];
    u8  key_count;
    u8  modifiers;
    u8  _pad;
    u64 update_count;
} KeyboardState;

/* ============================================================================
* Window (WM internal)
* ========================================================================== */
#define WIN_MAX_TITLE 64

typedef struct {
    i32  x, y;
    u32  w, h;
    i32  orig_x, orig_y;
    u32  orig_w, orig_h;
    char title[WIN_MAX_TITLE];
    u32  layer_id;        /* Chrome layer */
    u32  client_layer_id; /* Client layer */
    u64  hwnd;
    BOOL active;
    BOOL visible;
    BOOL minimized;
    BOOL maximized;
    BOOL dragging;
    i32  drag_offx, drag_offy;
} Window;

/* ============================================================================
* Prototypes
* ========================================================================== */
/* window.c */
void    window_init(Window *win, i32 x, i32 y, u32 w, u32 h, const char *title);
void    window_set_hwnd(Window *w, u64 hwnd);
BOOL    window_hit_title(const Window *w, i32 mx, i32 my);
BOOL    window_hit_close_btn(const Window *w, i32 mx, i32 my);
BOOL    window_hit_max_btn(const Window *w, i32 mx, i32 my);
BOOL    window_hit_min_btn(const Window *w, i32 mx, i32 my);
void    window_draw(const Window *w);
void    window_draw_chrome(const Window *w);
void    window_animate_minimize(Window *w);
void    window_animate_maximize(Window *w, u32 screen_w, u32 screen_h);
void    window_animate_restore(Window *w);

/* input.c */
int     input_open(void);
void    input_close(void);
int     input_read_mouse(MouseState *ms);
int     input_read_keyboard(KeyboardState *ks);

/* render.c */
int     render_get_screen_size(u32 *out_w, u32 *out_h);
void    render_clear(u32 argb);
void    render_present(void);
int     render_create_layer(const char *name, u32 w, u32 h);
void    render_destroy_layer(u32 layer_id);
void    render_set_layer_pos(u32 layer_id, i32 x, i32 y);
void    render_set_layer_size(u32 layer_id, u32 w, u32 h);
void    render_set_layer_vis(u32 layer_id, BOOL visible);
void    render_layer_fill_rect(u32 layer_id, i32 x, i32 y, u32 w, u32 h, u32 argb);
void    render_layer_draw_string(u32 layer_id, i32 x, i32 y, const char *s, u32 fg, u32 bg);
void    render_sleep_ms(u32 ms);

/* util */
u64     str_len(const char *s);
void    w1(const char *s);
void    w1_num(u64 v);
void    exit_app(i32 code);

extern BOOL g_need_present;