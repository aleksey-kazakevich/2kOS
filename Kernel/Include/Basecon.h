#pragma once

#include <Drivers/Framebuffer.h>
#include <SpinLock.h>
#include <Types.h>

#define BASECON_INPUT_BUFFER_SIZE 256
#define BASECON_HISTORY_SIZE 16
#define BASECON_KEY_QUEUE_SIZE 128
#define BASECON_MAX_WIDTH 256
#define BASECON_MAX_HEIGHT 128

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

    volatile BOOL PromptPending;

    BOOL WaitingForProgram;
    INT  WaitingPid;

    BOOL   CursorBlinkOn;
    BOOL   CursorBlinkShow;
    UINT32 CursorBlinkMs;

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

typedef VOID (*BaseconInputCallback)(const CHAR *Input, VOID *UserData);

INT  BaseconInit(Framebuffer *FB);
VOID BaseconClear(VOID);
VOID BaseconPutString(const CHAR *Str);
VOID BaseconPutChar(CHAR C);
INT  BaseconPrintf(BaseconMsgType Type, const CHAR *Fmt, ...);
VOID BaseconSetColors(FramebufferColor Fg, FramebufferColor Bg);
Basecon *BaseconGet(VOID);
VOID BaseconSetEnabled(BOOL Enabled);

VOID BaseconSetPrompt(const CHAR *Prompt);
VOID BaseconInputStart(VOID);
VOID BaseconInputEnd(VOID);
const CHAR* BaseconGetInput(VOID);
VOID BaseconProcessKey(UINT8 ScanCode, CHAR Ascii, UINT8 Modifiers, BOOL Pressed);
BOOL BaseconIsInputMode(VOID);
VOID BaseconSetInputCallback(BaseconInputCallback Callback, VOID *UserData);

VOID BaseconRedrawFull(VOID);
VOID BaseconCheckProgramStatus(VOID);

STATIC INLINE VOID BaseconSetPromptFixed(BOOL Enable) { (VOID)Enable; }
STATIC INLINE VOID BaseconAddToScrollback(const CHAR *Str) { (VOID)Str; }

VOID BaseconStartConsoleThread(VOID);

BOOL BaseconIsShutdown(VOID);
VOID BaseconShutdown(BOOL ClearScreen);