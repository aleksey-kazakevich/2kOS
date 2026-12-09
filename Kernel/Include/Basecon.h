#pragma once

#include <Drivers/Framebuffer.h>
#include <SpinLock.h>
#include <Types.h>

#define BASECON_INPUT_BUFFER_SIZE 256
#define BASECON_HISTORY_SIZE 16
#define BASECON_KEY_QUEUE_SIZE 128
#define BASECON_MAX_WIDTH 256
#define BASECON_MAX_HEIGHT 128
#define BASECON_PROMPT_ROW_INVALID  ((UINT32)-1)
/* Echo modes for BaseconReadLineEx. */
#define BASECON_ECHO_NONE  0
#define BASECON_ECHO_STAR  1
#define BASECON_ECHO_YES   2

typedef struct {
    CHAR Buffer[BASECON_INPUT_BUFFER_SIZE];
    UINT32 Length;
    UINT32 CursorPos;
    UINT32 ViewStart;
    UINT32 PromptRow;
} BaseconInputLine;

typedef struct {
    CHAR Lines[BASECON_HISTORY_SIZE][BASECON_INPUT_BUFFER_SIZE];
    UINT32 Count;
    UINT32 Current;
} BaseconHistory;

typedef struct {
    CHAR Ch;
    FramebufferColor Fg;
    FramebufferColor Bg;
} BaseconCell;

typedef struct {
    Framebuffer *FB;
    UINT32 Width;
    UINT32 Height;
    FramebufferColor Fg;
    FramebufferColor Bg;
    BOOL Initialized;

    BaseconCell Screen[BASECON_MAX_HEIGHT][BASECON_MAX_WIDTH];

    UINT32 CursorX;
    UINT32 CursorY;
    BOOL   CursorVisible;

    BaseconInputLine Input;
    BaseconHistory History;
    BOOL InputMode;
    CHAR Prompt[64];

    VOLATILE BOOL PromptPending;

    BOOL WaitingForProgram;
    INT  WaitingPid;

    BOOL   CursorBlinkOn;
    BOOL   CursorBlinkShow;
    UINT32 CursorBlinkMs;

    /* ANSI state machine */
    UINT8  AnsiState;         /* 0=normal, 1=ESC, 2=CSI, 3=CSI_priv, 4=OSC */
    UINT8  AnsiPriv;          /* '?' or 0 */
    UINT8  AnsiParams[8];     /* numeric params, up to 8 */
    UINT8  AnsiParamCount;
    UINT8  AnsiParamCur;      /* current param being built */
    BOOL   AnsiParamValid;    /* current param has digits */

    /* Saved cursor (ESC 7 / ESC 8) */
    UINT32 SavedCursorX;
    UINT32 SavedCursorY;

    SpinLock Lock;
} Basecon;

typedef enum {
    BASECON_TYPE_ERROR,
    BASECON_TYPE_INFO,
    BASECON_TYPE_SUCCESS,
    BASECON_TYPE_NORMAL,
    BASECON_TYPE_WARNING
} BaseconMsgType;

typedef struct {
    UINT8 ScanCode;
    CHAR  Ascii;
    UINT8 Modifiers;   /* <-- NEW: MOD_* bitmask from Ps2Keyboard */
    BOOL  Pressed;
} BaseconKeyEvent;

typedef VOID (*BaseconInputCallback)(CONST CHAR *Input, VOID *UserData);

INT  BaseconInit(Framebuffer *FB);
VOID BaseconClear(VOID);
VOID BaseconPutString(CONST CHAR *Str);
VOID BaseconPutChar(CHAR C);
INT  BaseconPrintf(BaseconMsgType Type, CONST CHAR *Fmt, ...);
VOID BaseconSetColors(FramebufferColor Fg, FramebufferColor Bg);
Basecon *BaseconGet(VOID);
VOID BaseconSetEnabled(BOOL Enabled);

VOID BaseconSetPrompt(CONST CHAR *Prompt);
VOID BaseconInputStart(VOID);
VOID BaseconInputEnd(VOID);
CONST CHAR* BaseconGetInput(VOID);
VOID BaseconProcessKey(UINT8 ScanCode, CHAR Ascii, UINT8 Modifiers, BOOL Pressed);
BOOL BaseconIsInputMode(VOID);
VOID BaseconSetInputCallback(BaseconInputCallback Callback, VOID *UserData);

VOID BaseconRedrawFull(VOID);
VOID BaseconCheckProgramStatus(VOID);

STATIC INLINE VOID BaseconSetPromptFixed(BOOL Enable) { (VOID)Enable; }
STATIC INLINE VOID BaseconAddToScrollback(CONST CHAR *Str) { (VOID)Str; }

VOID BaseconStartConsoleThread(VOID);

BOOL BaseconIsShutdown(VOID);
VOID BaseconShutdown(BOOL ClearScreen);

BOOL BaseconReadLine(CONST CHAR *Prompt, CHAR *Out, UINT32 MaxLen, BOOL Echo);
BOOL BaseconReadLineEx(CONST CHAR *Prompt, CHAR *Out, UINT32 MaxLen,
                       UINT8 EchoMode);
BOOL BaseconIsReadingLine(VOID);