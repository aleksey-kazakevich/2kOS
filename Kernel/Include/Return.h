#pragma once

#include <Types.h>

#define SUCCESS 0
#define INCORRECT_VALUE -1
#define NO_OBJECT -2
#define NOT_FOUND -3
#define IO_ERROR -4
#define NO_MEMORY -5
#define BUSY -6
#define NOT_IMPLEMENTED -7
#define NOT_SUPPORTED -8
#define CHECK_ERROR -9
#define UNKNOWN -10
#define ALREADY_EXISTS -11
#define GENERAL_ERROR -12
#define TIMEOUT -13
#define DEVICE_ERROR -14
#define DEVICE_INVALID -15
#define NOT_READY -16
#define PERMISSION_DENIED -17
#define OPERATION_DISABLED -18
#define CANCELED -19
#define ALREADY_RUNNING -20

// Do not use INCORRECT_ERROR_CODE in RETURN macro
#define INCORRECT_ERROR_CODE -999

STATIC INT LeastCode = ALREADY_RUNNING;

typedef struct {
    BOOL IsError;
    INT Code;
} ErrorState;

#define _RETURN_GET_ARG_2(_1, _2, NAME, ...) NAME
#define _RETURN_VOID_OR_VAL(...) _RETURN_GET_ARG_2(__VA_ARGS__, _RETURN_WITH_VAL, _RETURN_VOID)

#define _RETURN_VOID() return

#define _RETURN_WITH_VAL(val) do { \
        if (_Generic((0, val), int: 1, default: 0)) \
        { \
            long long _is_int = _Generic((0, val), int: 1, default: 0); \
            long long _v = _is_int ? (long long)_Generic((0, val), int: (0, val), default: 0) : 0; \
            if (_is_int && _v < LeastCode) { \
                return (_Generic((0, val), int: INCORRECT_ERROR_CODE, default: val)); \
            } \
        } \
        return val; \
    } while (0)

#define RETURN(...) _RETURN_VOID_OR_VAL(0, ##__VA_ARGS__)(__VA_ARGS__)

STATIC INLINE ErrorState IsError(INT Value) {
    if (Value < LeastCode) {
	ErrorState TrueState;
	TrueState.IsError = TRUE;
	TrueState.Code = INCORRECT_VALUE;
	RETURN(TrueState);
    }
    if (Value < 0) {
	ErrorState TrueState;
	TrueState.IsError = TRUE;
        TrueState.Code = Value;
	RETURN(TrueState);
    }
    ErrorState FalseState;
    FalseState.IsError = FALSE;
    FalseState.Code = 0;
    RETURN(FalseState);
}

STATIC INLINE CONST CHAR* ReturnCode2String(INT Code) {
    if (Code > 0) return "";
    if (Code < LeastCode) return "";
    switch (Code) {
        case SUCCESS: return "SUCCESS";
        case INCORRECT_VALUE: return "INCORRECT_VALUE";
        case NO_OBJECT: return "NO_OBJECT";
        case NOT_FOUND: return "NOT_FOUND";
        case IO_ERROR: return "IO_ERROR";
        case NO_MEMORY: return "NO_MEMORY";
        case BUSY: return "BUSY";
        case NOT_IMPLEMENTED: return "NOT_IMPLEMENTED";
        case NOT_SUPPORTED: return "NOT_SUPPORTED";
        case CHECK_ERROR: return "CHECK_ERROR";
        case UNKNOWN: return "UNKNOWN";
        case ALREADY_EXISTS: return "ALREADY_EXISTS";
        case GENERAL_ERROR: return "GENERAL_ERROR";
        case TIMEOUT: return "TIMEOUT";
        case DEVICE_ERROR: return "DEVICE_ERROR";
        case PERMISSION_DENIED: return "PERMISSION_DENIED";
        case DEVICE_INVALID: return "DEVICE_INVALID";
	case CANCELED: return "CANCELED";
	case ALREADY_RUNNING: return "ALREADY_RUNNING";
    }
    return "";
}
