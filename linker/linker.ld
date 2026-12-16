/* OrbitOS linker script — higher-half kernel.
 * Kernel is linked at KERNEL_VIRTUAL_BASE (0xC0000000) but the boot
 * trampoline (multiboot header + entry) must live in the first 4MB
 * of PHYSICAL memory because paging is not enabled yet when the
 * bootloader jumps to _start. We achieve this with AT() load-address
 * directives: sections are linked (vaddr) at the high address, but
 * loaded (paddr) at low physical address = vaddr - KERNEL_VIRTUAL_BASE.
 */

ENTRY(_start)

KERNEL_VIRTUAL_BASE = 0xC0000000;
KERNEL_LOAD_ADDRESS  = 0x00100000; /* 1MB physical, standard multiboot load point */

SECTIONS
{
    . = KERNEL_LOAD_ADDRESS;

    /* Boot trampoline: multiboot header + _start must be reachable by
     * the bootloader BEFORE paging is enabled, so this section is both
     * linked and loaded at a low physical address (no VMA offset). */
    .boot ALIGN(4K) :
    {
        *(.multiboot)
        *(.boot.text)
        *(.boot.data)
        *(.boot.bss)
    }

    . += KERNEL_VIRTUAL_BASE;

    .text ALIGN(4K) : AT(ADDR(.text) - KERNEL_VIRTUAL_BASE)
    {
        _kernel_text_start = .;
        *(.text)
        *(.text.*)
        _kernel_text_end = .;
    }

    .rodata ALIGN(4K) : AT(ADDR(.rodata) - KERNEL_VIRTUAL_BASE)
    {
        *(.rodata)
        *(.rodata.*)
    }

    .data ALIGN(4K) : AT(ADDR(.data) - KERNEL_VIRTUAL_BASE)
    {
        *(.data)
        *(.data.*)
    }

    .bss ALIGN(4K) : AT(ADDR(.bss) - KERNEL_VIRTUAL_BASE)
    {
        _kernel_bss_start = .;
        *(COMMON)
        *(.bss)
        *(.bss.*)
        _kernel_bss_end = .;
    }

    _kernel_end = .;
    _kernel_phys_end = . - KERNEL_VIRTUAL_BASE;
}
