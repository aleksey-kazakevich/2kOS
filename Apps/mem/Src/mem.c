/* User-space mem. Raw syscalls only. */
typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define NULL ((void *)0)

#define SYS_WRITE           1
#define SYS_EXIT           60
#define SYS_2KOS_MEMINFO   1125
#define SYS_2KOS_SMBIOS_MEM 1126

static inline u64 syscall3(u64 n, u64 a, u64 b, u64 c) {
    u64 r;
    __asm__ volatile (
        "mov %1, %%rax\n\t"
        "mov %2, %%rdi\n\t"
        "mov %3, %%rsi\n\t"
        "mov %4, %%rdx\n\t"
        "syscall\n\t"
        "mov %%rax, %0"
        : "=r"(r)
        : "r"(n), "r"(a), "r"(b), "r"(c)
        : "rax", "rcx", "r11", "rdi", "rsi", "rdx", "memory"
    );
    return r;
}

static u64 slen(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}

static void w1(const char *s) {
    syscall3(SYS_WRITE, 1, (u64)s, slen(s));
}

static void w1u64(u64 v) {
    char buf[32];
    int i = 0;
    if (v == 0) {
        buf[i++] = '0';
    } else {
        char tmp[32];
        int j = 0;
        while (v > 0) {
            tmp[j++] = '0' + (v % 10);
            v /= 10;
        }
        while (j > 0) buf[i++] = tmp[--j];
    }
    buf[i] = '\0';
    w1(buf);
}

static void w1u32(u32 v) { w1u64((u64)v); }
static void w1u16(u16 v) { w1u64((u64)v); }

typedef struct {
    u64 TotalPhysical;
    u64 UsedPhysical;
    u64 FreePhysical;
    u64 TotalHeap;
    u64 UsedHeap;
    u64 FreeHeap;
    u64 LargestFreeBlock;
    u32 HeapBlocks;
    u32 HeapUsed;
    u32 HeapFree;
    u32 PageCachePages;
    u32 PageCacheDirty;
    u32 PageCacheMax;
    u64 PageCacheHits;
    u64 PageCacheMisses;
    u64 PageCacheEvicts;
    u64 PageCacheWritebacks;
} MemInfo;

typedef struct {
    u8  Location;
    u8  Use;
    u8  ErrorCorrection;
    u32 MaximumCapacityKB;
    u16 NumberOfDevices;
} SmbiosMemArrayInfo;

typedef struct {
    u16 TotalWidth;
    u16 DataWidth;
    u32 SizeMB;
    u8  FormFactor;
    u8  MemoryType;
    u16 TypeDetail;
    u16 SpeedMHz;
    char DeviceLocator[32];
    char BankLocator[32];
    char Manufacturer[32];
    char PartNumber[32];
    char SerialNumber[32];
    u8  Rank;
    u16 ConfiguredSpeedMHz;
    u16 MinVoltage;
    u16 MaxVoltage;
    u16 ConfiguredVoltage;
} SmbiosMemDeviceInfo;

typedef struct {
    u32 ArrayCount;
    u32 DeviceCount;
    SmbiosMemArrayInfo Arrays[4];
    SmbiosMemDeviceInfo  Devices[16];
} SmbiosMemInfo;

static const char *mem_type_name(u8 type) {
    switch (type) {
        case 0x01: return "Other";
        case 0x02: return "Unknown";
        case 0x03: return "DRAM";
        case 0x04: return "EDRAM";
        case 0x05: return "VRAM";
        case 0x06: return "SRAM";
        case 0x07: return "RAM";
        case 0x08: return "ROM";
        case 0x09: return "FLASH";
        case 0x0A: return "EEPROM";
        case 0x0B: return "FEPROM";
        case 0x0C: return "EPROM";
        case 0x0D: return "CDRAM";
        case 0x0E: return "3DRAM";
        case 0x0F: return "SDRAM";
        case 0x10: return "SGRAM";
        case 0x11: return "RDRAM";
        case 0x12: return "DDR";
        case 0x13: return "DDR2";
        case 0x14: return "DDR2 FB-DIMM";
        case 0x18: return "DDR3";
        case 0x19: return "FBD2";
        case 0x1A: return "DDR4";
        case 0x1B: return "LPDDR";
        case 0x1C: return "LPDDR2";
        case 0x1D: return "LPDDR3";
        case 0x1E: return "LPDDR4";
        case 0x1F: return "Z-RAM";
        case 0x20: return "RDRAM 2";
        case 0x21: return "RDRAM 3";
        case 0x22: return "DDR5";
        case 0x23: return "LPDDR5";
        case 0x24: return "HBM";
        case 0x25: return "HBM2";
        case 0x26: return "HBM3";
        default:   return "Reserved";
    }
}

static const char *form_factor_name(u8 ff) {
    switch (ff) {
        case 0x01: return "Other";
        case 0x02: return "Unknown";
        case 0x03: return "SIMM";
        case 0x04: return "SIP";
        case 0x05: return "Chip";
        case 0x06: return "DIP";
        case 0x07: return "ZIP";
        case 0x08: return "Proprietary Card";
        case 0x09: return "DIMM";
        case 0x0A: return "TSOP";
        case 0x0B: return "Row of chips";
        case 0x0C: return "RIMM";
        case 0x0D: return "SO-DIMM";
        case 0x0E: return "SRIMM";
        case 0x0F: return "SMD";
        case 0x10: return "SSMP";
        case 0x11: return "SFP";
        case 0x12: return "2FBGA";
        case 0x13: return "FBGA";
        case 0x14: return "LGA";
        default:   return "Unknown";
    }
}

static const char *location_name(u8 loc) {
    switch (loc) {
        case 0x01: return "Other";
        case 0x02: return "Unknown";
        case 0x03: return "System board";
        case 0x04: return "ISA add-on card";
        case 0x05: return "EISA add-on card";
        case 0x06: return "PCI add-on card";
        case 0x07: return "MCA add-on card";
        case 0x08: return "PCMCIA add-on card";
        case 0x09: return "Proprietary add-on card";
        case 0x0A: return "NuBus";
        case 0xA0: return "PC-98/C20 add-on card";
        case 0xA1: return "PC-98/C24 add-on card";
        case 0xA2: return "PC-98/E add-on card";
        case 0xA3: return "PC-98/Local bus add-on card";
        case 0xA4: return "CXL add-on card";
        default:   return "Unknown";
    }
}

static const char *ecc_name(u8 ecc) {
    switch (ecc) {
        case 0x01: return "Other";
        case 0x02: return "Unknown";
        case 0x03: return "None";
        case 0x04: return "Parity";
        case 0x05: return "Single-bit ECC";
        case 0x06: return "Multi-bit ECC";
        case 0x07: return "CRC";
        default:   return "Unknown";
    }
}

static void print_size_mb(u64 mb) {
    if (mb >= 1024) {
        w1u64(mb / 1024);
        w1(" GB");
    } else {
        w1u64(mb);
        w1(" MB");
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    
    w1("=== Memory Information ===\n\n");
    
    // 1. Physical memory
    MemInfo mi;
    i64 rc = syscall3(SYS_2KOS_MEMINFO, (u64)&mi, sizeof(mi), 0);
    if (rc < 0) {
        w1("mem: cannot get memory info\n");
        syscall3(SYS_EXIT, 1, 0, 0);
    }
    
    w1("--- Physical Memory ---\n");
    w1("  Total:     ");
    print_size_mb(mi.TotalPhysical / (1024 * 1024));
    w1("\n");
    w1("  Used:      ");
    print_size_mb(mi.UsedPhysical / (1024 * 1024));
    w1("\n");
    w1("  Free:      ");
    print_size_mb(mi.FreePhysical / (1024 * 1024));
    w1("\n\n");
    
    // 2. Heap
    w1("--- Kernel Heap ---\n");
    w1("  Total:     ");
    print_size_mb(mi.TotalHeap / (1024 * 1024));
    w1("\n");
    w1("  Used:      ");
    print_size_mb(mi.UsedHeap / (1024 * 1024));
    w1("\n");
    w1("  Free:      ");
    print_size_mb(mi.FreeHeap / (1024 * 1024));
    w1("\n");
    w1("  Largest:   ");
    print_size_mb(mi.LargestFreeBlock / (1024 * 1024));
    w1("\n");
    w1("  Blocks:    ");
    w1u32(mi.HeapBlocks);
    w1(" (used=");
    w1u32(mi.HeapUsed);
    w1(", free=");
    w1u32(mi.HeapFree);
    w1(")\n\n");
    
    // 3. Page cache
    w1("--- Page Cache ---\n");
    w1("  Pages:     ");
    w1u32(mi.PageCachePages);
    w1(" / ");
    w1u32(mi.PageCacheMax);
    w1("\n");
    w1("  Dirty:     ");
    w1u32(mi.PageCacheDirty);
    w1("\n");
    w1("  Hits:      ");
    w1u64(mi.PageCacheHits);
    w1("\n");
    w1("  Misses:    ");
    w1u64(mi.PageCacheMisses);
    w1("\n");
    w1("  Evicts:    ");
    w1u64(mi.PageCacheEvicts);
    w1("\n");
    w1("  Writebacks:");
    w1u64(mi.PageCacheWritebacks);
    w1("\n\n");
    
    // 4. SMBIOS memory
    SmbiosMemInfo smi;
    rc = syscall3(SYS_2KOS_SMBIOS_MEM, (u64)&smi, sizeof(smi), 0);
    if (rc < 0) {
        w1("--- SMBIOS Memory ---\n");
        w1("  (not available)\n");
    } else {
        w1("--- SMBIOS Memory Arrays ---\n");
        for (u32 i = 0; i < smi.ArrayCount; i++) {
            SmbiosMemArrayInfo *a = &smi.Arrays[i];
            w1("  Array #");
            w1u32(i);
            w1(":\n");
            w1("    Location:    ");
            w1(location_name(a->Location));
            w1("\n");
            w1("    Use:         ");
            w1(a->Use == 0x03 ? "System memory" : "Other");
            w1("\n");
            w1("    ECC:         ");
            w1(ecc_name(a->ErrorCorrection));
            w1("\n");
            w1("    Max capacity: ");
            print_size_mb(a->MaximumCapacityKB / 1024);
            w1("\n");
            w1("    Devices:     ");
            w1u32(a->NumberOfDevices);
            w1("\n");
        }
        w1("\n");
        
        w1("--- SMBIOS Memory Devices ---\n");
        for (u32 i = 0; i < smi.DeviceCount; i++) {
            SmbiosMemDeviceInfo *d = &smi.Devices[i];
            w1("  Device #");
            w1u32(i);
            w1(":\n");
            w1("    Locator:     ");
            w1(d->DeviceLocator[0] ? d->DeviceLocator : "(unknown)");
            w1("\n");
            w1("    Bank:        ");
            w1(d->BankLocator[0] ? d->BankLocator : "(unknown)");
            w1("\n");
            w1("    Manufacturer:");
            w1(d->Manufacturer[0] ? d->Manufacturer : "(unknown)");
            w1("\n");
            w1("    Part Number: ");
            w1(d->PartNumber[0] ? d->PartNumber : "(unknown)");
            w1("\n");
            w1("    Serial:      ");
            w1(d->SerialNumber[0] ? d->SerialNumber : "(unknown)");
            w1("\n");
            w1("    Size:        ");
            w1u32(d->SizeMB);
            w1(" MB\n");
            w1("    Form Factor: ");
            w1(form_factor_name(d->FormFactor));
            w1("\n");
            w1("    Type:        ");
            w1(mem_type_name(d->MemoryType));
            w1("\n");
            w1("    Speed:       ");
            w1u32(d->SpeedMHz);
            w1(" MHz\n");
            w1("    Config speed:");
            w1u32(d->ConfiguredSpeedMHz);
            w1(" MHz\n");
            w1("    Width:       ");
            w1u32(d->TotalWidth);
            w1(" bits (data: ");
            w1u32(d->DataWidth);
            w1(")\n");
            w1("    Rank:        ");
            w1u32(d->Rank);
            w1("\n");
            if (d->MinVoltage || d->MaxVoltage || d->ConfiguredVoltage) {
                w1("    Voltage:     ");
                w1u32(d->MinVoltage);
                w1("-");
                w1u32(d->MaxVoltage);
                w1(" mV (config: ");
                w1u32(d->ConfiguredVoltage);
                w1(" mV)\n");
            }
            w1("\n");
        }
    }
    
    return 0;
}