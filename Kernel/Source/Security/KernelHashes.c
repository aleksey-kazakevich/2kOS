/* Build.py bootstrap stub. Overwritten by GenKernelHashes.py. */
#include <Types.h>
#include <Security/Integrity.h>
__attribute__((section(".hashdata"), used, aligned(4096)))
IntegrityRegion GKernelRegions[INTEGRITY_MAX_REGIONS];
__attribute__((section(".hashdata"), used))
UINT32 GKernelRegionCount = 0;
