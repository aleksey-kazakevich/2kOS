#include <2kwm.h>

int render_get_screen_size(u32 *out_w, u32 *out_h) {
    if (!out_w || !out_h) return -1;
    u32 info[2] = {0, 0};
    u64 rc = sc3(SYS_2KOS_GDL, GDL_CMD_GET_INFO, (u64)info, 0);
    if ((i64)rc < 0) return -1;
    *out_w = info[0];
    *out_h = info[1];
    return 0;
}

void render_clear(u32 argb) {
    sc3(SYS_2KOS_GDL, GDL_CMD_CLEAR, argb, 0);
}

void render_present(void) {
    sc3(SYS_2KOS_GDL, GDL_CMD_PRESENT, 1, 0);
}

int render_create_layer(const char *name, u32 w, u32 h) {
    u64 rc = sc6(SYS_2KOS_GDL, GDL_CMD_CREATE_LAYER,
                 (u64)name, (u64)w, (u64)h, 0, 0);
    if ((i64)rc < 0) return -1;
    return (int)rc;
}

void render_destroy_layer(u32 layer_id) {
    sc6(SYS_2KOS_GDL, GDL_CMD_DESTROY_LAYER,
        (u64)layer_id, 0, 0, 0, 0);
}

void render_set_layer_pos(u32 layer_id, i32 x, i32 y) {
    sc6(SYS_2KOS_GDL, GDL_CMD_SET_LAYER_POS,
        (u64)layer_id, (u64)(i64)x, (u64)(i64)y, 0, 0);
}

void render_set_layer_size(u32 layer_id, u32 w, u32 h) {
    sc6(SYS_2KOS_GDL, GDL_CMD_SET_LAYER_SIZE,
        (u64)layer_id, (u64)w, (u64)h, 0, 0);
}

void render_set_layer_vis(u32 layer_id, BOOL visible) {
    sc6(SYS_2KOS_GDL, GDL_CMD_SET_LAYER_VIS,
        (u64)layer_id, (u64)visible, 0, 0, 0);
}

void render_layer_fill_rect(u32 layer_id, i32 x, i32 y, u32 w, u32 h, u32 argb) {
    u64 pos = ((u64)(u32)y << 16) | (u32)(u16)x;
    u64 size = ((u64)(u32)h << 16) | (u32)(u16)w;
    sc6(SYS_2KOS_GDL, GDL_CMD_LAYER_FILL_RECT,
        (u64)layer_id, pos, size, (u64)argb, 0);
}

void render_layer_draw_string(u32 layer_id, i32 x, i32 y, const char *s, u32 fg, u32 bg) {
    u64 pos = ((u64)(u32)y << 16) | (u32)(u16)x;
    sc6(SYS_2KOS_GDL, GDL_CMD_LAYER_DRAW_STRING,
        (u64)layer_id, pos, (u64)fg, (u64)bg, (u64)s);
}

void render_sleep_ms(u32 ms) {
    if (ms == 0) return;
    u64 start = sc0(SYS_GETTICKS);
    u64 need = (u64)ms * 1000;
    while (sc0(SYS_GETTICKS) - start < need) {
        for (volatile int i = 0; i < 1000; i++) {}
    }
}