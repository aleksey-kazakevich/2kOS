#pragma once

/* ============================================================================
* 2kWM Client Library
*
* Provides a simple API for writing graphical applications for 2kWM.
* Handles connection to WM, message queue, and basic drawing.
*
* Usage:
*   1. wm_init(x, y, w, h, "Title") — connect and create window
*   2. Main loop:
*      while (wm_get_message(&msg)) {
*          switch (msg.msg) {
*              case WM_PAINT:   draw_content(); break;
*              case WM_CLOSE:   wm_quit(); break;
*          }
*      }
*   3. wm_quit() — cleanup and exit
* ========================================================================== */

/* ============================================================================
* Types
* ========================================================================== */
typedef unsigned long       u64;
typedef long                i64;
typedef unsigned int        u32;
typedef int                 i32;
typedef unsigned short      u16;
typedef unsigned char       u8;
typedef int                 BOOL;
#define TRUE  1
#define FALSE 0
#define NULL  ((void *)0)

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
#define WM_MBUTTONDOWN      0x0207
#define WM_MBUTTONUP        0x0208
#define WM_MOUSEWHEEL       0x020A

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
* Initialization / Cleanup
* ========================================================================== */

/*
* wm_init — connect to WM and create a window.
* Returns hwnd on success, 0 on failure.
*
* After WM_CREATE message, wparam contains the GDL layer_id
* for the CLIENT area only. The chrome (title bar, buttons)
* is managed by WM in a separate layer and cannot be overwritten.
*/
u64 wm_init(i32 x, i32 y, u32 w, u32 h, const char *title);

/*
* Disconnect from WM and destroy the window.
* Call this before exiting.
*/
void wm_quit(void);

/* ============================================================================
* Message loop
* ========================================================================== */

/*
* Get the next message from the queue (blocking).
* Returns TRUE if a message was received, FALSE on error.
*/
BOOL wm_get_message(wm_msg *out);

/*
* Peek at the next message without removing it (non-blocking).
* Returns TRUE if a message is available, FALSE otherwise.
*/
BOOL wm_peek_message(wm_msg *out);

/*
* Post a message to another window (or self).
*/
void wm_post_message(u64 target_hwnd, u32 msg, u64 wparam, i64 lparam);

/* ============================================================================
* Window info
* ========================================================================== */

/* Get the GDL layer ID for drawing */
u32 wm_get_layer(void);

/* Get window dimensions */
u32 wm_get_width(void);
u32 wm_get_height(void);

/* Get hwnd */
u64 wm_get_hwnd(void);

/* ============================================================================
* Drawing (GDL wrappers)
* ========================================================================== */

/* Fill a rectangle in the window's layer */
void wm_fill_rect(i32 x, i32 y, u32 w, u32 h, u32 argb);

/* Draw a string in the window's layer */
void wm_draw_string(i32 x, i32 y, const char *s, u32 fg, u32 bg);

/* Clear the entire window with a color */
void wm_clear(u32 argb);

/* ============================================================================
* Utilities
* ========================================================================== */

/* Get system ticks (microseconds) */
u64 wm_get_ticks(void);

/* Sleep for milliseconds */
void wm_sleep_ms(u32 ms);

/* Print to stdout */
void wm_print(const char *s);
void wm_print_num(u64 v);