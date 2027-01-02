#include <wm.h>

#define SYS_EXIT 60
#define SYS_2KOS_KOBJ_OPEN  1100
#define SYS_2KOS_KOBJ_CLOSE 1101
#define SYS_2KOS_KOBJ_WRITE 1103
#define KOBJ_ACCESS_WRITE   2

static inline u64 sc1(u64 n, u64 a) {
    u64 r;
    __asm__ volatile(
        "mov %1,%%rax; mov %2,%%rdi; syscall; mov %%rax,%0"
        : "=r"(r) : "r"(n), "r"(a)
        : "rax", "rcx", "r11", "rdi", "memory"
    );
    return r;
}

static inline u64 sc3(u64 n, u64 a, u64 b, u64 c) {
    u64 r;
    __asm__ volatile(
        "syscall"
        : "=a"(r)
        : "a"(n), "D"(a), "S"(b), "d"(c)
        : "rcx", "r11", "memory"
    );
    return r;
}

static u32 g_layer_id = 0;

static void draw_content(void) {
    if (g_layer_id == 0) return;
    u32 w = wm_get_width();
    u32 h = wm_get_height();
    if (w == 0 || h == 0) return;
    
    for (u32 y = 0; y < h; y += 4) {
        u32 c = 0xFF000000 | ((y * 0xFF / h) << 8);
        wm_fill_rect(0, (i32)y, w, 4, c);
    }
    wm_draw_string(20, 30, "Hello from wmtest!", 0xFFFFFFFF, 0x00000000);
    wm_draw_string(20, 60, "Try minimize/maximize/close", 0xFFFFFF00, 0x00000000);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    u64 hwnd = wm_init(100, 100, 400, 300, "wmtest window");
    if (hwnd == 0) {
        sc1(SYS_EXIT, 1);
    }

    wm_msg msg;
    while (wm_get_message(&msg)) {
        switch (msg.msg) {
            case WM_CREATE:
                g_layer_id = (u32)msg.wparam;
                draw_content();
                break;

            case WM_PAINT:
                draw_content();
                break;

            case WM_SIZE:
                draw_content();
                break;

            case WM_CLOSE:
		wm_post_message(wm_get_hwnd(), WM_DESTROY, 0, 0);
                wm_quit();
                sc1(SYS_EXIT, 0);
                break;

            default:
                break;
        }
    }

    wm_quit();
    sc1(SYS_EXIT, 0);
    return 0;
}