#include <ExceptionHelper.h>
#include <Interrupt.h>
#include <Asm/Cpu.h>
#include <Types.h>

VOID SimdErrorHandler(InterruptFrame *Frame) {
    UINT32 Mxcsr;
    
    /* Reading MXCSR */
    asm VOLATILE("stmxcsr %0" : "=m"(Mxcsr));
    
    HANDLE_EXCEPTION(Frame, "simd error");
}
