#include <2kwm.h>

static i64 g_mouse_fd = -1;
static i64 g_kbd_fd   = -1;

int input_open(void) {
    g_mouse_fd = (i64)sc3(SYS_2KOS_KOBJ_OPEN,
                          (u64)"\\Device\\Mouse",
                          KOBJ_ACCESS_READ, 0);
    if (g_mouse_fd < 0) return -1;

    g_kbd_fd = (i64)sc3(SYS_2KOS_KOBJ_OPEN,
                        (u64)"\\Device\\Keyboard",
                        KOBJ_ACCESS_READ, 0);
    if (g_kbd_fd < 0) {
        sc1(SYS_2KOS_KOBJ_CLOSE, (u64)g_mouse_fd);
        g_mouse_fd = -1;
        return -1;
    }
    return 0;
}

void input_close(void) {
    if (g_mouse_fd >= 0) {
        sc1(SYS_2KOS_KOBJ_CLOSE, (u64)g_mouse_fd);
        g_mouse_fd = -1;
    }
    if (g_kbd_fd >= 0) {
        sc1(SYS_2KOS_KOBJ_CLOSE, (u64)g_kbd_fd);
        g_kbd_fd = -1;
    }
}

int input_read_mouse(MouseState *ms) {
    if (g_mouse_fd < 0 || !ms) return -1;
    u64 got = sc3(SYS_2KOS_KOBJ_READ,
                  (u64)g_mouse_fd,
                  (u64)ms,
                  sizeof(MouseState));
    if (got != sizeof(MouseState)) return -1;
    return 0;
}

int input_read_keyboard(KeyboardState *ks) {
    if (g_kbd_fd < 0 || !ks) return -1;
    u64 got = sc3(SYS_2KOS_KOBJ_READ,
                  (u64)g_kbd_fd,
                  (u64)ks,
                  sizeof(KeyboardState));
    if (got != sizeof(KeyboardState)) return -1;
    return 0;
}