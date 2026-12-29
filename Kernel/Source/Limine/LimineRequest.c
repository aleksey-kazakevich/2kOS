#include <Limine/limine.h>
#include <Types.h>

__attribute__((section(".limine_reqs"), used))
struct limine_framebuffer_request fb_req = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR 
};

__attribute__((section(".limine_reqs"), used))
struct limine_memmap_request memmap_req = {
    .id = LIMINE_MEMMAP_REQUEST_ID,
    .revision = 1, // For memmap revision 1 is better
    .response = NULLPTR
};

__attribute__((section(".limine_reqs"), used))
struct limine_hhdm_request hhdm_req = {
    .id = LIMINE_HHDM_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR
};

__attribute__((section(".limine_reqs"), used))
struct limine_executable_address_request kernel_addr_req = {
    .id = LIMINE_EXECUTABLE_ADDRESS_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR
};

__attribute__((section(".limine_reqs"), used))
struct limine_firmware_type_request firmware_req = {
    .id = LIMINE_FIRMWARE_TYPE_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR
};

__attribute__((section(".limine_reqs"), used))
struct limine_rsdp_request rsdp_req = {
    .id = LIMINE_RSDP_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR
};

__attribute__((section(".limine_reqs"), used))
struct limine_executable_cmdline_request cmdline_req = {
    .id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR
};

__attribute__((section(".limine_reqs"), used))
struct limine_module_request module_req = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR
};

__attribute__((section(".limine_reqs"), used))
struct limine_mp_request mp_req = {
    .id = LIMINE_MP_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR,
    .flags = 0
};

__attribute__((section(".limine_reqs"), used))
struct limine_smbios_request smbios_req = {
    .id = LIMINE_SMBIOS_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR
};

__attribute__((section(".limine_reqs"), used))
struct limine_paging_mode_request paging_req = {
    .id       = LIMINE_PAGING_MODE_REQUEST_ID,
    .revision = 0,
    .response = NULLPTR,
    .mode     = LIMINE_PAGING_MODE_X86_64_5LVL,   // what we ask for
    .max_mode = LIMINE_PAGING_MODE_X86_64_5LVL,   // upper bound
    .min_mode = LIMINE_PAGING_MODE_X86_64_4LVL,   // lower bound
};

BOOL LimineSmbiosAvailable(VOID) {
    return smbios_req.response != NULLPTR &&
           (smbios_req.response->entry_32 != NULLPTR ||
            smbios_req.response->entry_64 != NULLPTR);
}

VOID *LimineGetSmbios32(VOID) {
    if (!smbios_req.response) return NULLPTR;
    return smbios_req.response->entry_32;
}

VOID *LimineGetSmbios64(VOID) {
    if (!smbios_req.response) return NULLPTR;
    return smbios_req.response->entry_64;
}
