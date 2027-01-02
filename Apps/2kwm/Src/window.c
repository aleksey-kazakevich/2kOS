#include <2kwm.h>
#include <wm_msg.h>

extern wm_client_state *find_client(u64 hwnd);
extern void send_event_to_client(wm_client_state *c, u32 msg, u64 wparam, i64 lparam);

void window_init(Window *w, i32 x, i32 y, u32 width, u32 height, const char *title) {
    w->x = x;
    w->y = y;
    w->w = width;
    w->h = height;
    w->orig_x = x;
    w->orig_y = y;
    w->orig_w = width;
    w->orig_h = height;

    u32 i = 0;
    while (title[i] && i < sizeof(w->title) - 1) {
        w->title[i] = title[i];
        i++;
    }
    w->title[i] = '\0';

    w->layer_id = 0;
    w->client_layer_id = 0;
    w->hwnd = 0;
    w->active = FALSE;
    w->visible = FALSE;
    w->minimized = FALSE;
    w->maximized = FALSE;
    w->dragging = FALSE;
    w->drag_offx = 0;
    w->drag_offy = 0;
}

void window_set_hwnd(Window *w, u64 hwnd) {
    w->hwnd = hwnd;
}

BOOL window_hit_title(const Window *w, i32 mx, i32 my) {
    if (mx < w->x || mx >= w->x + (i32)w->w) return FALSE;
    if (my < w->y || my >= w->y + WIN_TITLE_H) return FALSE;
    i32 btn_area_x = w->x + (i32)w->w - WIN_BORDER - WIN_BTN_RIGHT_M -
                     3 * WIN_BTN_W - 2 * WIN_BTN_GAP;
    if (mx >= btn_area_x) return FALSE;
    return TRUE;
}

static i32 btn_x(const Window *w, u32 index_from_right) {
    return (i32)w->w - WIN_BORDER - WIN_BTN_RIGHT_M -
           (i32)((index_from_right + 1) * WIN_BTN_W + index_from_right * WIN_BTN_GAP);
}

static i32 btn_y_local(void) {
    return WIN_BORDER + (WIN_TITLE_H - WIN_BTN_H) / 2;
}

BOOL window_hit_close_btn(const Window *w, i32 mx, i32 my) {
    i32 bx = w->x + (i32)w->w - WIN_BORDER - WIN_BTN_RIGHT_M - WIN_BTN_W;
    i32 by = w->y + WIN_BORDER + (WIN_TITLE_H - WIN_BTN_H) / 2;
    return mx >= bx && mx < bx + WIN_BTN_W && my >= by && my < by + WIN_BTN_H;
}

BOOL window_hit_max_btn(const Window *w, i32 mx, i32 my) {
    i32 bx = w->x + (i32)w->w - WIN_BORDER - WIN_BTN_RIGHT_M - WIN_BTN_W * 2 - WIN_BTN_GAP;
    i32 by = w->y + WIN_BORDER + (WIN_TITLE_H - WIN_BTN_H) / 2;
    return mx >= bx && mx < bx + WIN_BTN_W && my >= by && my < by + WIN_BTN_H;
}

BOOL window_hit_min_btn(const Window *w, i32 mx, i32 my) {
    i32 bx = w->x + (i32)w->w - WIN_BORDER - WIN_BTN_RIGHT_M - WIN_BTN_W * 3 - WIN_BTN_GAP * 2;
    i32 by = w->y + WIN_BORDER + (WIN_TITLE_H - WIN_BTN_H) / 2;
    return mx >= bx && mx < bx + WIN_BTN_W && my >= by && my < by + WIN_BTN_H;
}

void window_draw_chrome(const Window *w) {
    u32 layer = w->layer_id;
    u32 width = w->w, height = w->h;

    /* Border */
    render_layer_fill_rect(layer, 0, 0, width, 1, WIN95_BTNHILIGHT);
    render_layer_fill_rect(layer, 0, 0, 1, height, WIN95_BTNHILIGHT);
    render_layer_fill_rect(layer, 0, (i32)height - 1, width, 1, WIN95_BTNDARK);
    render_layer_fill_rect(layer, (i32)width - 1, 0, 1, height, WIN95_BTNDARK);
    render_layer_fill_rect(layer, 1, 1, width - 2, 1, WIN95_BTNSHADOW);
    render_layer_fill_rect(layer, 1, 1, 1, height - 2, WIN95_BTNSHADOW);

    /* Title bar */
    render_layer_fill_rect(layer,
        WIN_BORDER, WIN_BORDER,
        width - WIN_BORDER * 2, WIN_TITLE_H,
        WIN95_HIGHLIGHT);

    /* Title text */
    render_layer_draw_string(layer,
        WIN_BORDER + 4, WIN_BORDER + 3,
        w->title, WIN95_HILIGHTTEXT, WIN95_HIGHLIGHT);

    /* Close button [X] */
    i32 cx = btn_x(w, 0), cy = btn_y_local();
    render_layer_fill_rect(layer, cx, cy, WIN_BTN_W, WIN_BTN_H, WIN95_BTNFACE);
    render_layer_fill_rect(layer, cx, cy, WIN_BTN_W, 1, WIN95_BTNHILIGHT);
    render_layer_fill_rect(layer, cx, cy, 1, WIN_BTN_H, WIN95_BTNHILIGHT);
    render_layer_fill_rect(layer, cx, cy + WIN_BTN_H - 1, WIN_BTN_W, 1, WIN95_BTNDARK);
    render_layer_fill_rect(layer, cx + WIN_BTN_W - 1, cy, 1, WIN_BTN_H, WIN95_BTNDARK);
    render_layer_draw_string(layer, cx + 4, cy + 1, "X", WIN95_BTNTEXT, WIN95_BTNFACE);

    /* Maximize button [□] */
    i32 mx = btn_x(w, 1), my = btn_y_local();
    render_layer_fill_rect(layer, mx, my, WIN_BTN_W, WIN_BTN_H, WIN95_BTNFACE);
    render_layer_fill_rect(layer, mx, my, WIN_BTN_W, 1, WIN95_BTNHILIGHT);
    render_layer_fill_rect(layer, mx, my, 1, WIN_BTN_H, WIN95_BTNHILIGHT);
    render_layer_fill_rect(layer, mx, my + WIN_BTN_H - 1, WIN_BTN_W, 1, WIN95_BTNDARK);
    render_layer_fill_rect(layer, mx + WIN_BTN_W - 1, my, 1, WIN_BTN_H, WIN95_BTNDARK);
    render_layer_fill_rect(layer, mx + 3, my + 3, WIN_BTN_W - 6, WIN_BTN_H - 6, WIN95_BTNTEXT);

    /* Minimize button [_] */
    i32 nx = btn_x(w, 2), ny = btn_y_local();
    render_layer_fill_rect(layer, nx, ny, WIN_BTN_W, WIN_BTN_H, WIN95_BTNFACE);
    render_layer_fill_rect(layer, nx, ny, WIN_BTN_W, 1, WIN95_BTNHILIGHT);
    render_layer_fill_rect(layer, nx, ny, 1, WIN_BTN_H, WIN95_BTNHILIGHT);
    render_layer_fill_rect(layer, nx, ny + WIN_BTN_H - 1, WIN_BTN_W, 1, WIN95_BTNDARK);
    render_layer_fill_rect(layer, nx + WIN_BTN_W - 1, ny, 1, WIN_BTN_H, WIN95_BTNDARK);
    render_layer_fill_rect(layer, nx + 3, ny + WIN_BTN_H - 4, WIN_BTN_W - 6, 2, WIN95_BTNTEXT);
}

void window_draw(const Window *w) {
    window_draw_chrome(w);
}

void window_animate_minimize(Window *w) {
    if (w->minimized) return;
    
    render_set_layer_vis(w->client_layer_id, FALSE);
    
    u32 target_h = WIN_TITLE_H + WIN_BORDER * 2;
    i32 step = (i32)w->h / 8;
    if (step < 4) step = 4;

    while ((i32)w->h > (i32)target_h + step) {
        w->h -= (u32)step;
        render_set_layer_size(w->layer_id, w->w, w->h);
        window_draw_chrome(w);
        render_present();
        render_sleep_ms(10);
    }
    w->h = target_h;
    render_set_layer_size(w->layer_id, w->w, w->h);
    window_draw_chrome(w);
    w->minimized = TRUE;
}

void window_animate_maximize(Window *w, u32 screen_w, u32 screen_h) {
    if (w->maximized) return;
    
    if (!w->minimized) {
        w->orig_x = w->x;
        w->orig_y = w->y;
        w->orig_w = w->w;
        w->orig_h = w->h;
    }

    i32 step_x = (i32)(screen_w - w->w) / 8;
    i32 step_y = (i32)(screen_h - w->h) / 8;
    if (step_x < 4) step_x = 4;
    if (step_y < 4) step_y = 4;

    while (w->w < screen_w || w->h < screen_h) {
        if (w->w < screen_w) {
            w->w += (u32)step_x;
            if (w->w > screen_w) w->w = screen_w;
        }
        if (w->h < screen_h) {
            w->h += (u32)step_y;
            if (w->h > screen_h) w->h = screen_h;
        }
        w->x = 0;
        w->y = 0;
        render_set_layer_pos(w->layer_id, 0, 0);
        render_set_layer_size(w->layer_id, w->w, w->h);
        render_set_layer_pos(w->client_layer_id, WIN_BORDER, WIN_BORDER + WIN_TITLE_H);
        render_set_layer_size(w->client_layer_id, w->w - WIN_BORDER * 2, w->h - WIN_TITLE_H - WIN_BORDER * 2);
        window_draw_chrome(w);
        render_present();
        render_sleep_ms(10);
    }
    w->maximized = TRUE;
    w->minimized = FALSE;
    
    render_set_layer_vis(w->client_layer_id, TRUE);
    window_draw_chrome(w);
    render_present();
    
    wm_client_state *c = find_client(w->hwnd);
    if (c && c->active) {
        u32 client_w = w->w - WIN_BORDER * 2;
        u32 client_h = w->h - WIN_TITLE_H - WIN_BORDER * 2;
        u64 size_param = ((u64)client_h << 32) | client_w;
        send_event_to_client(c, WM_SIZE, size_param, 0);
        send_event_to_client(c, WM_PAINT, 0, 0);
    }
}

void window_animate_restore(Window *w) {
    if (!w->maximized) return;
    
    i32 step_x = ((i32)w->w - (i32)w->orig_w) / 8;
    i32 step_y = ((i32)w->h - (i32)w->orig_h) / 8;
    if (step_x < 4) step_x = 4;
    if (step_y < 4) step_y = 4;

    while ((i32)w->w > (i32)w->orig_w + step_x ||
           (i32)w->h > (i32)w->orig_h + step_y) {
        if ((i32)w->w > (i32)w->orig_w + step_x) w->w -= (u32)step_x;
        else w->w = w->orig_w;
        if ((i32)w->h > (i32)w->orig_h + step_y) w->h -= (u32)step_y;
        else w->h = w->orig_h;
        w->x = w->orig_x;
        w->y = w->orig_y;
        render_set_layer_pos(w->layer_id, w->x, w->y);
        render_set_layer_size(w->layer_id, w->w, w->h);
        render_set_layer_pos(w->client_layer_id, w->x + WIN_BORDER, w->y + WIN_BORDER + WIN_TITLE_H);
        render_set_layer_size(w->client_layer_id, w->w - WIN_BORDER * 2, w->h - WIN_TITLE_H - WIN_BORDER * 2);
        window_draw_chrome(w);
        render_present();
        render_sleep_ms(10);
    }
    w->x = w->orig_x;
    w->y = w->orig_y;
    w->w = w->orig_w;
    w->h = w->orig_h;
    render_set_layer_pos(w->layer_id, w->x, w->y);
    render_set_layer_size(w->layer_id, w->w, w->h);
    render_set_layer_pos(w->client_layer_id, w->x + WIN_BORDER, w->y + WIN_BORDER + WIN_TITLE_H);
    render_set_layer_size(w->client_layer_id, w->w - WIN_BORDER * 2, w->h - WIN_TITLE_H - WIN_BORDER * 2);
    
    render_set_layer_vis(w->client_layer_id, TRUE);
    window_draw_chrome(w);
    render_present();
    
    wm_client_state *c = find_client(w->hwnd);
    if (c && c->active) {
        u32 client_w = w->w - WIN_BORDER * 2;
        u32 client_h = w->h - WIN_TITLE_H - WIN_BORDER * 2;
        u64 size_param = ((u64)client_h << 32) | client_w;
        send_event_to_client(c, WM_SIZE, size_param, 0);
        send_event_to_client(c, WM_PAINT, 0, 0);
    }
    
    w->maximized = FALSE;
}