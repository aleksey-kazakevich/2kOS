#include <2kwm.h>
#include <wm_msg.h>

/* ============================================================================
* Globals
* ========================================================================== */
static wm_ctrl *g_ctrl_header = NULL;
static u64     g_ctrl_addr    = 0;
i64            g_ctrl_handle  = 0;

#define WM_MAX_CLIENTS 64
static wm_client_state g_clients[WM_MAX_CLIENTS];
static u32             g_client_count = 0;

/* ============================================================================
* Helpers
* ========================================================================== */
u64 str_len(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

void w1(const char *s) {
    sc3(SYS_WRITE, 1, (u64)s, str_len(s));
}

void w1_num(u64 v) {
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

void exit_app(i32 code) {
    sc1(SYS_EXIT, (u64)code);
    for (;;) __asm__ volatile("hlt");
}

/* ============================================================================
* Window management
* ========================================================================== */
#define MAX_WINDOWS 16

static Window   g_windows[MAX_WINDOWS];
static u32      g_window_count = 0;
static i32      g_active_window = -1;
static MouseState g_prev_mouse = {0};
BOOL            g_need_present = FALSE;
static u32      g_screen_w = 0;
static u32      g_screen_h = 0;

static i32 create_window(i32 x, i32 y, u32 w, u32 h, const char *title) {
    if (g_window_count >= MAX_WINDOWS) return -1;

    i32 idx = (i32)g_window_count;
    Window *win = &g_windows[idx];
    window_init(win, x, y, w, h, title);

    /* Chrome layer */
    char chrome_name[32];
    chrome_name[0] = 'w';
    chrome_name[1] = '0' + (char)idx;
    chrome_name[2] = '_';
    chrome_name[3] = 'c';
    chrome_name[4] = '\0';

    i32 chrome_id = render_create_layer(chrome_name, w, h);
    if (chrome_id < 0) return -1;

    char client_name[32];
    client_name[0] = 'w';
    client_name[1] = '0' + (char)idx;
    client_name[2] = '_';
    client_name[3] = 'u';
    client_name[4] = '\0';

    u32 client_w = w - WIN_BORDER * 2;
    u32 client_h = h - WIN_TITLE_H - WIN_BORDER * 2;
    i32 client_id = render_create_layer(client_name, client_w, client_h);
    if (client_id < 0) {
        render_destroy_layer(chrome_id);
        return -1;
    }

    win->layer_id = (u32)chrome_id;
    win->client_layer_id = (u32)client_id;
    win->visible = TRUE;
    win->active = TRUE;

    render_set_layer_pos(win->layer_id, win->x, win->y);
    render_set_layer_pos(win->client_layer_id, win->x + WIN_BORDER, win->y + WIN_BORDER + WIN_TITLE_H);
    render_set_layer_vis(win->layer_id, TRUE);
    render_set_layer_vis(win->client_layer_id, TRUE);

    window_draw_chrome(win);
    g_need_present = TRUE;

    g_window_count++;
    g_active_window = idx;

    return idx;
}

__attribute__((unused)) static void destroy_window(i32 idx) {
    if (idx < 0 || idx >= (i32)g_window_count) return;

    Window *win = &g_windows[idx];
    render_destroy_layer(win->layer_id);

    for (i32 i = idx; i < (i32)g_window_count - 1; i++) {
        g_windows[i] = g_windows[i + 1];
    }
    g_window_count--;

    if (g_active_window >= (i32)g_window_count) {
        g_active_window = (i32)g_window_count - 1;
    }
    g_need_present = TRUE;
}

/* ============================================================================
* WM message system
* ========================================================================== */
wm_client_state *find_client(u64 hwnd) {
    u32 i;
    for (i = 0; i < g_client_count; i++) {
        if (g_clients[i].hwnd == hwnd && g_clients[i].active)
            return &g_clients[i];
    }
    return NULL;
}

static BOOL open_client_queues(wm_client_state *c, const char *queue_name,
                               const char *post_name) {
    i64 qfd = sc3(SYS_OPEN, (u64)queue_name, O_RDWR, 0);
    if (qfd < 0) return FALSE;
    u64 qaddr = sc6(SYS_MMAP, 0, sizeof(wm_queue),
                    PROT_READ | PROT_WRITE, MAP_SHARED, (u64)qfd, 0);
    sc1(SYS_CLOSE, (u64)qfd);
    if (qaddr > 0x00007FFFFFFFFFFFULL) return FALSE;

    wm_queue *q = (wm_queue *)qaddr;
    if (q->magic != WM_QUEUE_MAGIC) {
        sc3(SYS_MUNMAP, qaddr, sizeof(wm_queue), 0);
        return FALSE;
    }

    i64 pfd = sc3(SYS_OPEN, (u64)post_name, O_RDWR, 0);
    if (pfd < 0) {
        sc3(SYS_MUNMAP, qaddr, sizeof(wm_queue), 0);
        return FALSE;
    }
    u64 paddr = sc6(SYS_MMAP, 0, sizeof(wm_queue),
                    PROT_READ | PROT_WRITE, MAP_SHARED, (u64)pfd, 0);
    sc1(SYS_CLOSE, (u64)pfd);
    if (paddr > 0x00007FFFFFFFFFFFULL) {
        sc3(SYS_MUNMAP, qaddr, sizeof(wm_queue), 0);
        return FALSE;
    }

    wm_queue *p = (wm_queue *)paddr;
    if (p->magic != WM_QUEUE_MAGIC) {
        sc3(SYS_MUNMAP, qaddr, sizeof(wm_queue), 0);
        sc3(SYS_MUNMAP, paddr, sizeof(wm_queue), 0);
        return FALSE;
    }

    c->queue = q;
    c->post  = p;
    c->queue_addr = qaddr;
    c->post_addr  = paddr;
    return TRUE;
}

void send_event_to_client(wm_client_state *c, u32 msg, u64 wparam, i64 lparam) {
    if (!c || !c->queue) return;
    wm_msg m;
    m.hwnd = c->hwnd;
    m.msg = msg;
    m.wparam = wparam;
    m.lparam = lparam;
    m.time = sc0(SYS_GETTICKS);
    wm_queue_push(c->queue, &m);
}

static void process_client_posts(wm_client_state *c) {
    if (!c || !c->post) return;
    wm_msg m;
    while (wm_queue_pop(c->post, &m)) {
        switch (m.msg) {
            case WM_CLOSE:
            case WM_DESTROY:
                c->active = FALSE;
                for (u32 i = 0; i < g_window_count; i++) {
                    if (g_windows[i].hwnd == c->hwnd) {
                        render_destroy_layer(g_windows[i].layer_id);
                        render_destroy_layer(g_windows[i].client_layer_id);
                        for (u32 j = i; j < g_window_count - 1; j++) {
                            g_windows[j] = g_windows[j + 1];
                        }
                        g_window_count--;
                        if (g_active_window >= (i32)g_window_count) {
                            g_active_window = (i32)g_window_count - 1;
                        }
                        g_need_present = TRUE;
                        break;
                    }
                }
                break;
        }
    }
}

static void scan_registry(void) {
    if (!g_ctrl_header) return;
    u32 i;
    for (i = 0; i < WM_MAX_WINDOWS; i++) {
        wm_ctrl_slot *s = &g_ctrl_header->slots[i];
        if (s->state == WM_SLOT_WAITING) {
            u64 hwnd = s->hwnd;
            s->state = WM_SLOT_ACTIVE;

            if (g_client_count < WM_MAX_CLIENTS) {
                wm_client_state *c = &g_clients[g_client_count++];
                c->hwnd = hwnd;
                c->active = TRUE;
                c->queue = NULL;
                c->post = NULL;
                if (!open_client_queues(c, s->queue_shm, s->post_shm)) {
                    c->active = FALSE;
                    s->state = WM_SLOT_FREE;
                    continue;
                }

                i32 idx = create_window(s->x, s->y, s->w, s->h, s->title);
                if (idx >= 0) {
                    g_windows[idx].hwnd = hwnd;
                    send_event_to_client(c, WM_CREATE,
                                         (u64)g_windows[idx].client_layer_id, 0);
                }
            }
        }
    }
}

static void handle_window_click(Window *win, i32 mx, i32 my) {
    if (window_hit_close_btn(win, mx, my)) {
        wm_client_state *c = find_client(win->hwnd);
        if (c && c->active) {
            send_event_to_client(c, WM_CLOSE, 0, 0);
        }
        return;
    }
    if (window_hit_max_btn(win, mx, my)) {
        if (win->maximized) {
            window_animate_restore(win);
        } else {
            window_animate_maximize(win, g_screen_w, g_screen_h);
        }
        return;
    }
    if (window_hit_min_btn(win, mx, my)) {
        window_animate_minimize(win);
        return;
    }
}

/* ============================================================================
* Main
* ========================================================================== */
int main(int argc, char **argv) {
    (void)argc; (void)argv;

    w1("2kwm: starting\n");

    sc0(SYS_2KOS_BASECON_SHUTDOWN);
    w1("2kwm: basecon shutdown\n");

    if (render_get_screen_size(&g_screen_w, &g_screen_h) != 0) {
        w1("2kwm: cannot query screen size\n");
        exit_app(1);
    }
    w1("2kwm: screen "); w1_num(g_screen_w); w1("x"); w1_num(g_screen_h); w1("\n");
    render_clear(0xFF008080);
    g_need_present = TRUE;

    if (input_open() != 0) {
        w1("2kwm: cannot open input devices\n");
        exit_app(1);
    }

    /* Initialize control shm */
    {
        i64 fd = sc3(SYS_OPEN, (u64)"/Device/Shm/wm_ctrl", O_CREAT | O_RDWR, 0666);
        if (fd >= 0) {
            sc3(SYS_FTRUNCATE, (u64)fd, sizeof(wm_ctrl), 0);
            u64 addr = sc6(SYS_MMAP, 0, sizeof(wm_ctrl),
                           PROT_READ | PROT_WRITE, MAP_SHARED, (u64)fd, 0);
            sc1(SYS_CLOSE, (u64)fd);
            if (addr <= 0x00007FFFFFFFFFFFULL) {
                g_ctrl_addr = addr;
                g_ctrl_header = (wm_ctrl *)addr;
                g_ctrl_handle = (i64)addr;
                if (g_ctrl_header->magic != WM_CTRL_MAGIC) {
                    g_ctrl_header->magic = WM_CTRL_MAGIC;
                    g_ctrl_header->version = 1;
                    g_ctrl_header->slot_count = WM_MAX_WINDOWS;
                    g_ctrl_header->next_hwnd = 1;
                    u32 i;
                    for (i = 0; i < WM_MAX_WINDOWS; i++) {
                        g_ctrl_header->slots[i].state = WM_SLOT_FREE;
                        g_ctrl_header->slots[i].hwnd = 0;
                    }
                }
                w1("wm: control shm initialized\n");
            }
        }
    }

    w1("2kwm: running (ESC to quit)\n");

    for (;;) {
        MouseState    ms;
        KeyboardState ks;

        int mr = input_read_mouse(&ms);
        int kr = input_read_keyboard(&ks);

        if (kr == 0 && ks.key_count > 0) {
            for (u8 i = 0; i < ks.key_count; i++) {
                if (ks.scancodes[i] == SCAN_ESC) {
                    w1("2kwm: ESC pressed, exiting\n");
                    goto cleanup;
                }
            }
        }

        scan_registry();

        {
            u32 i;
            for (i = 0; i < g_client_count; i++) {
                if (g_clients[i].active) {
                    process_client_posts(&g_clients[i]);
                }
            }
        }

		if (g_window_count > 0 && g_active_window >= 0) {
			Window *win = &g_windows[g_active_window];

			if (mr == 0) {
				if (ms.left && !g_prev_mouse.left) {
					BOOL hit_close = window_hit_close_btn(win, ms.x, ms.y);
					BOOL hit_max   = window_hit_max_btn(win, ms.x, ms.y);
					BOOL hit_min   = window_hit_min_btn(win, ms.x, ms.y);
					BOOL hit_title = window_hit_title(win, ms.x, ms.y);

					if (hit_close || hit_max || hit_min) {
						handle_window_click(win, ms.x, ms.y);
					} else if (hit_title) {
						win->dragging = TRUE;
						win->drag_offx = ms.x - win->x;
						win->drag_offy = ms.y - win->y;
					}
				}

				if (win->dragging && ms.left) {
					i32 new_x = ms.x - win->drag_offx;
					i32 new_y = ms.y - win->drag_offy;

					if (new_x + (i32)win->w < 50) new_x = 50 - (i32)win->w;
					if (new_y + (i32)win->h < 50) new_y = 50 - (i32)win->h;
					if (new_x > (i32)g_screen_w - 50) new_x = (i32)g_screen_w - 50;
					if (new_y > (i32)g_screen_h - 50) new_y = (i32)g_screen_h - 50;

					if (new_x != win->x || new_y != win->y) {
						win->x = new_x;
						win->y = new_y;
						render_set_layer_pos(win->layer_id, win->x, win->y);
						render_set_layer_pos(win->client_layer_id,
											 win->x + WIN_BORDER,
											 win->y + WIN_BORDER + WIN_TITLE_H);
						g_need_present = TRUE;
					}
				}

				if (!ms.left && g_prev_mouse.left) {
					win->dragging = FALSE;
				}

				g_prev_mouse = ms;
			}
		}

        if (g_need_present) {
            render_present();
            g_need_present = FALSE;
        }

        for (volatile int j = 0; j < 200000; j++) { __asm__ volatile("pause"); }
    }

cleanup:
    input_close();
    w1("2kwm: exited cleanly\n");
    return 0;
}