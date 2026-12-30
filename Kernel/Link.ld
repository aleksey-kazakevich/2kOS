OUTPUT_FORMAT(elf64-x86-64)
ENTRY(LongModeEntry)

PHDRS
{
    text        PT_LOAD FLAGS(5);  /* PF_R | PF_X */
    rodata      PT_LOAD FLAGS(4);  /* PF_R        */
    hashdata    PT_LOAD FLAGS(4);  /* PF_R        */
    data        PT_LOAD FLAGS(6);  /* PF_R | PF_W */
    bss         PT_LOAD FLAGS(6);
}

SECTIONS
{
    KernelVirtStart = 0xFFFFFFFF80200000;
    KernelPhysStart = 0x200000; /* Физический старт на 2 МиБ */

    . = KernelVirtStart;

    /*
     * .text PHDR:
     *   1. .limine_reqs  — Limine записывает сюда .response.
     *      Лежит в начале сегмента, на отдельной странице.
     *   2. реальный код  — начинается с KernelTextStart (выровнен
     *      на 4 KiB), поэтому .limine_reqs НЕ попадает в диапазон
     *      [KernelTextStart, KernelTextEnd) и НЕ хэшируется.
     *
     * Порядок PHDR не меняется: .text остаётся первым PT_LOAD,
     * монотонное возрастание p_vaddr сохранено — Limine доволен.
     */
    .text : AT(KernelPhysStart) {
        . = ALIGN(8);
        KEEP(*(.limine_reqs))
        KEEP(*(.limine_reqs.*))
        . = ALIGN(4096);

        KernelTextStart = .;
        *(.text)
        *(.text*)
        *(.apboot)

        . = ALIGN(4096);
        __vrf_start = .;
        KEEP(*(.vrf))
        __vrf_end = .;

        KernelTextEnd = .;
    } :text

    . = ALIGN(4096);

    KernelRodataStart = .;
    .rodata : AT(KernelPhysStart + (KernelRodataStart - KernelVirtStart)) {
        *(.rodata)
        *(.rodata*)
        KEEP(*(.checksum))

        /* .canary и .vrf_canary — данные, остаются в .rodata */
        . = ALIGN(4096);
        __canary_start = .;
        KEEP(*(.canary))
        __canary_end = .;

        . = ALIGN(4096);
        __vrf_canary_start = .;
        KEEP(*(.vrf_canary))
        __vrf_canary_end = .;
    } :rodata
    KernelRodataEnd = .;

    . = ALIGN(4096);

    KernelHashdataStart = .;
    .hashdata : AT(KernelPhysStart + (KernelHashdataStart - KernelVirtStart)) {
        KEEP(*(.hashdata))
    } :hashdata
    KernelHashdataEnd = .;

    . = ALIGN(4096);

    KernelDataStart = .;
    .data : AT(KernelPhysStart + (KernelDataStart - KernelVirtStart)) {
        *(.data)
        *(.data*)
    } :data
    KernelDataEnd = .;

    . = ALIGN(4096);

    KernelBssStart = .;
    .bss : AT(KernelPhysStart + (KernelBssStart - KernelVirtStart)) {
        *(.bss)
        *(.bss*)
        *(COMMON)

        . = ALIGN(16);
        StackStart = .;
        . += 262144; /* 256 KiB stack */
        StackEnd = .;

        . = ALIGN(16);
        TssBuffer = .;
        . += 104;
    } :bss
    KernelBssEnd = .;

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.got)
        *(.got.plt)
        *(.plt)
        *(.note.GNU-stack)
    }

    KernelVirtEnd = .;
    KernelPhysEnd = KernelPhysStart + (KernelVirtEnd - KernelVirtStart);
    KernelSize = KernelVirtEnd - KernelVirtStart;
}