#pragma once

#include <Types.h>

VOID RngInit(VOID);
VOID RngMemZero(VOID *Ptr, UINT32 Len);
INT RngGetRandomBytes(UINT8 *Buf, UINT32 Len);
VOID RngReseed(VOID);
