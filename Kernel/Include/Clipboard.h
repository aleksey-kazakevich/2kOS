#pragma once

#include <Types.h>

#define CLIPBOARD_MAX_SIZE 65536

VOID  ClipboardInit(VOID);
VOID  ClipboardSet(const CHAR *Text, UINT32 Len);
UINT32 ClipboardGet(CHAR *Out, UINT32 MaxLen);
BOOL  ClipboardIsEmpty(VOID);
VOID  ClipboardClear(VOID);
