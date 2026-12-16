#include "orbitos.h"

static uint16_t *const VGA_BUFFER = (uint16_t *)VGA_ADDRESS;

static size_t terminal_row = 0;
static size_t terminal_column = 0;

/* System Tables */
gdt_entry_t gdt_entries[6];
gdt_ptr_t gdt_ptr;
idt_entry_t idt_entries[256];
idt_ptr_t idt_ptr;
tss_entry_t tss_entry;

/* Active Shell Palette & Themes */
static vga_color_t shell_text_color = VGA_COLOR_WHITE;
static theme_t active_theme;

/* PIT & Shell State */
static volatile uint64_t timer_ticks = 0;
static char cmd_buffer[MAX_COMMAND_LEN];
static size_t cmd_index = 0;

/* Command History State */
static char history[MAX_HISTORY][MAX_COMMAND_LEN];
static int history_count = 0;

/* Heap Memory Allocator State */
static uint8_t heap_memory[HEAP_SIZE] __attribute__((aligned(16)));
static heap_block_t *heap_start = NULL;
static spinlock_t heap_lock = {0};

/* Disk-backed In-Memory File System (MicroFS) */
static vfs_file_t vfs_files[MAX_FILES];

/* Real preemptive kernel-thread scheduler state */
static task_t tasks[MAX_TASKS];
static task_t *current_task = NULL;
static int task_count = 0;

/* Mouse Pointer State & RGBA 16x16 Cursor Overlay */
static int mouse_x = 40;
static int mouse_y = 12;
static uint8_t mouse_cycle = 0;
static int8_t mouse_byte[3];

static const uint32_t MOUSE_CURSOR_RGBA[16][16] = {
    {0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFF000000, 0xFF000000, 0xFF000000, 0xFF000000, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF, 0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0xFFFFFFFF, 0xFFFFFFFF, 0, 0, 0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0xFFFFFFFF, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}};

/* GUI Compositor State */
static window_t *window_list_head = NULL;

/* Runtime-detected linear framebuffer (replaces the old hardcoded,
 * memory-corrupting VGA_GFX_ADDRESS). NULL/0 until init_vbe_graphics()
 * finds and maps a real one. */
static uint32_t *gfx_framebuffer = NULL;
static uint32_t gfx_fb_width = 0;
static uint32_t gfx_fb_height = 0;
static uint8_t gfx_available = 0;

/* Physical Memory Manager (bitmap frame allocator) */
#define PMM_MAX_FRAMES (256 * 1024) /* covers up to 1GB of RAM at 4KB/frame */
static uint32_t pmm_bitmap[PMM_MAX_FRAMES / 32];
static uint32_t pmm_total_frames = 0;
static uint32_t pmm_used_frames = 0;

/* Static pool of extra page tables used to bootstrap new virtual
 * mappings (e.g. the graphics framebuffer, ELF segments) without a
 * chicken-and-egg problem: this pool lives in kernel .bss, which is
 * guaranteed to sit inside the first 4MB physical region already
 * identity-mapped by boot.asm, so it's always safely writable. */
#define MAX_EXTRA_PAGE_TABLES 48
static uint32_t extra_page_tables[MAX_EXTRA_PAGE_TABLES][1024] __attribute__((aligned(4096)));
static int extra_pt_used = 0;

/* ATA PIO disk state */
static uint8_t ata_present = 0;

/* Loopback-only "socket" table; see honesty note on init_e1000_net */
typedef struct socket_entry
{
    uint16_t local_port;
    uint8_t state; // 0: CLOSED, 1: LISTEN
} socket_entry_t;
static socket_entry_t socket_table[16];

extern uint32_t _kernel_phys_end;

/* ===================== Bare-metal Utility Functions ===================== */
static int strcmp(const char *s1, const char *s2)
{
    while (*s1 && (*s1 == *s2))
    {
        s1++;
        s2++;
    }
    return *(unsigned char *)s1 - *(unsigned char *)s2;
}

static int strncmp(const char *s1, const char *s2, size_t n)
{
    while (n && *s1 && (*s1 == *s2))
    {
        s1++;
        s2++;
        n--;
    }
    if (n == 0)
        return 0;
    return *(unsigned char *)s1 - *(unsigned char *)s2;
}

static void strcpy(char *dest, const char *src)
{
    while ((*dest++ = *src++))
        ;
}

static size_t strlen(const char *str)
{
    size_t len = 0;
    while (str[len])
        len++;
    return len;
}

static void *memset(void *dst, int val, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++)
        d[i] = (uint8_t)val;
    return dst;
}

static void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}

static void u64_to_str(uint64_t num, char *str)
{
    char temp[32];
    int i = 0;
    if (num == 0)
    {
        str[0] = '0';
        str[1] = '\0';
        return;
    }
    while (num > 0)
    {
        temp[i++] = '0' + (num % 10);
        num /= 10;
    }
    int j = 0;
    while (i > 0)
    {
        str[j++] = temp[--i];
    }
    str[j] = '\0';
}

static void hex_to_str(uintptr_t val, char *str)
{
    const char hex_chars[] = "0123456789ABCDEF";
    str[0] = '0';
    str[1] = 'x';
    for (int i = (sizeof(uintptr_t) * 2) - 1; i >= 0; i--)
    {
        str[2 + i] = hex_chars[val & 0x0F];
        val >>= 4;
    }
    str[2 + (sizeof(uintptr_t) * 2)] = '\0';
}

/* US QWERTY set-1 scancode -> ASCII table. The original kernel
 * referenced `scancode_ascii[scancode]` in the keyboard ISR without
 * this table existing anywhere, which meant the file could not link. */
static const char scancode_ascii[128] = {
    [0x01] = 27, [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9', [0x0B] = '0', [0x0C] = '-', [0x0D] = '=', [0x0E] = '\b', [0x0F] = '\t', [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't', [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p', [0x1A] = '[', [0x1B] = ']', [0x1C] = '\n', [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g', [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l', [0x27] = ';', [0x28] = '\'', [0x29] = '`', [0x2B] = '\\', [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b', [0x31] = 'n', [0x32] = 'm', [0x33] = ',', [0x34] = '.', [0x35] = '/', [0x37] = '*', [0x39] = ' '};

/* ===================== Spinlock (used by heap + scheduler) ===================== */
void spinlock_lock(spinlock_t *lock)
{
    while (__sync_lock_test_and_set(&lock->locked, 1))
    {
        __asm__ __volatile__("pause");
    }
}

void spinlock_unlock(spinlock_t *lock)
{
    __sync_lock_release(&lock->locked);
}

/* ===================== Theme Engine ===================== */
void init_theme(uint8_t is_dark)
{
    if (is_dark)
    {
        active_theme.bg_color = 0x001A1A1A;
        active_theme.titlebar_gradient_start = 0x002D2D2D;
        active_theme.titlebar_gradient_end = 0x004A4A4A;
        active_theme.border_color = 0x00555555;
        active_theme.text_primary = 0x00FFFFFF;
        active_theme.text_secondary = 0x00AAAAAA;
        active_theme.widget_bg = 0x00333333;
        active_theme.widget_active = 0x00007ACC;
    }
    else
    {
        active_theme.bg_color = 0x00E0E0E0;
        active_theme.titlebar_gradient_start = 0x000050A0;
        active_theme.titlebar_gradient_end = 0x000080FF;
        active_theme.border_color = 0x00888888;
        active_theme.text_primary = 0x00000000;
        active_theme.text_secondary = 0x00444444;
        active_theme.widget_bg = 0x00CCCCCC;
        active_theme.widget_active = 0x0000A2FF;
    }
}

/* ===================== Physical Memory Manager ===================== */
/* Bitmap frame allocator over the RAM multiboot reports. Frame 0 is
 * always marked used (NULL guard). Frames covering the kernel image
 * itself and the low 1MB (BIOS/VGA/reserved area) are reserved so we
 * never hand out memory we're already using. */
static inline void pmm_set(uint32_t frame)
{
    pmm_bitmap[frame / 32] |= (1u << (frame % 32));
}
static inline void pmm_clear(uint32_t frame)
{
    pmm_bitmap[frame / 32] &= ~(1u << (frame % 32));
}
static inline int pmm_test(uint32_t frame)
{
    return (pmm_bitmap[frame / 32] >> (frame % 32)) & 1;
}

void init_pmm(multiboot_info_t *mbi)
{
    uint32_t mem_kb = 8 * 1024; /* conservative fallback: assume 8MB */
    if (mbi && (mbi->flags & 0x1))
    {
        mem_kb = 1024 /*low 1MB*/ + mbi->mem_upper;
    }

    pmm_total_frames = (mem_kb * 1024) / PAGE_SIZE;
    if (pmm_total_frames > PMM_MAX_FRAMES)
        pmm_total_frames = PMM_MAX_FRAMES;

    /* Start with everything marked USED, then free what's safe to hand out. */
    for (uint32_t i = 0; i < PMM_MAX_FRAMES / 32; i++)
        pmm_bitmap[i] = 0xFFFFFFFF;

    uint32_t kernel_end_frame = ((uint32_t)(uintptr_t)&_kernel_phys_end) / PAGE_SIZE + 1;
    /* Reserve low 1MB + kernel image + our early page-table pool headroom. */
    uint32_t reserved_end = kernel_end_frame + 64;

    for (uint32_t f = reserved_end; f < pmm_total_frames; f++)
    {
        pmm_clear(f);
    }
    pmm_used_frames = reserved_end;

    char buf[16];
    serial_print("[PMM] Physical frame allocator: ");
    u64_to_str(pmm_total_frames, buf);
    serial_print(buf);
    serial_print(" frames total, ");
    u64_to_str(pmm_total_frames - reserved_end, buf);
    serial_print(buf);
    serial_print(" free.\n");
}

uint32_t pmm_alloc_frame(void)
{
    for (uint32_t f = 0; f < pmm_total_frames; f++)
    {
        if (!pmm_test(f))
        {
            pmm_set(f);
            pmm_used_frames++;
            return f * PAGE_SIZE;
        }
    }
    return 0; /* out of memory */
}

void pmm_free_frame(uint32_t frame_phys)
{
    uint32_t f = frame_phys / PAGE_SIZE;
    if (f < pmm_total_frames && pmm_test(f))
    {
        pmm_clear(f);
        pmm_used_frames--;
    }
}

uint32_t pmm_frames_free(void) { return pmm_total_frames - pmm_used_frames; }
uint32_t pmm_frames_total(void) { return pmm_total_frames; }

/* ===================== Paging: dynamic virtual mappings ===================== */
/* Maps one 4KB page. Extends boot_page_directory (already active via
 * CR3, set up in boot.asm) with page tables drawn from a static pool
 * that's guaranteed reachable, avoiding the bootstrap chicken-and-egg
 * problem of "can't write a new page table until paging can reach it". */
/* boot_page_directory/boot_page_table1 are defined in boot.asm's
 * .boot.data section, which - unlike every other section - is
 * deliberately linked at its LOW physical address (see linker.ld;
 * it must be reachable before paging exists). That means the raw
 * symbol address C sees for them is that low physical address, which
 * is NOT mapped from our higher-half virtual address space once
 * boot.asm removes the identity mapping. Every C-side access to them
 * must go through this translated alias instead of the bare name. */
static inline uint32_t *kernel_pd(void)
{
    return (uint32_t *)((uintptr_t)boot_page_directory + KERNEL_VIRTUAL_BASE);
}

void paging_map_page(uint32_t virt, uint32_t phys, uint32_t flags)
{
    uint32_t pdi = virt >> 22;
    uint32_t pti = (virt >> 12) & 0x3FF;
    uint32_t *pd = kernel_pd();

    if (!(pd[pdi] & PAGE_PRESENT))
    {
        if (extra_pt_used >= MAX_EXTRA_PAGE_TABLES)
        {
            serial_print("[PAGING] FATAL: extra page table pool exhausted.\n");
            return;
        }
        uint32_t *new_table = extra_page_tables[extra_pt_used++];
        for (int i = 0; i < 1024; i++)
            new_table[i] = 0;
        uint32_t new_table_phys = (uint32_t)(uintptr_t)new_table - KERNEL_VIRTUAL_BASE;
        pd[pdi] = (new_table_phys & 0xFFFFF000) | PAGE_PRESENT | PAGE_WRITABLE | (flags & PAGE_USER);
    }
    else if (flags & PAGE_USER)
    {
        /* Widen an existing kernel-only directory entry to user-accessible
         * if a later mapping in the same 4MB region needs it. */
        pd[pdi] |= PAGE_USER;
    }

    uint32_t table_phys = pd[pdi] & 0xFFFFF000;
    uint32_t *table_virt = (uint32_t *)(uintptr_t)(table_phys + KERNEL_VIRTUAL_BASE);
    table_virt[pti] = (phys & 0xFFFFF000) | (flags & 0xFFF) | PAGE_PRESENT;

    __asm__ __volatile__("invlpg (%0)" : : "r"(virt) : "memory");
}

void init_paging(multiboot_info_t *mbi)
{
    (void)mbi;
    /* Paging is already active (boot.asm enabled it before jumping to
     * the higher half). We just confirm state and log it here; actual
     * dynamic mapping happens on demand via paging_map_page(). */
    serial_print("[MMU] Higher-half paging active. Kernel mapped at 0xC0000000.\n");
}

/* ===================== Heap Allocator (kmalloc / kfree) ===================== */
void init_heap(void)
{
    heap_start = (heap_block_t *)heap_memory;
    heap_start->size = HEAP_SIZE - sizeof(heap_block_t);
    heap_start->is_free = 1;
    heap_start->next = NULL;
}

void *kmalloc(size_t size)
{
    if (size == 0)
        return NULL;
    if (size % 8 != 0)
        size += 8 - (size % 8);

    spinlock_lock(&heap_lock);
    heap_block_t *curr = heap_start;
    while (curr)
    {
        if (curr->is_free && curr->size >= size)
        {
            if (curr->size >= size + sizeof(heap_block_t) + 8)
            {
                heap_block_t *new_block = (heap_block_t *)((uint8_t *)curr + sizeof(heap_block_t) + size);
                new_block->size = curr->size - size - sizeof(heap_block_t);
                new_block->is_free = 1;
                new_block->next = curr->next;

                curr->size = size;
                curr->next = new_block;
            }
            curr->is_free = 0;
            spinlock_unlock(&heap_lock);
            return (void *)((uint8_t *)curr + sizeof(heap_block_t));
        }
        curr = curr->next;
    }
    spinlock_unlock(&heap_lock);
    return NULL;
}

void kfree(void *ptr)
{
    if (!ptr)
        return;
    spinlock_lock(&heap_lock);
    heap_block_t *block = (heap_block_t *)((uint8_t *)ptr - sizeof(heap_block_t));
    block->is_free = 1;

    heap_block_t *curr = heap_start;
    while (curr && curr->next)
    {
        if (curr->is_free && curr->next->is_free)
        {
            curr->size += sizeof(heap_block_t) + curr->next->size;
            curr->next = curr->next->next;
        }
        else
        {
            curr = curr->next;
        }
    }
    spinlock_unlock(&heap_lock);
}

size_t heap_get_used(void)
{
    size_t used = 0;
    heap_block_t *curr = heap_start;
    while (curr)
    {
        if (!curr->is_free)
            used += curr->size + sizeof(heap_block_t);
        curr = curr->next;
    }
    return used;
}

/* ===================== CMOS Real-Time Clock (RTC) Driver ===================== */
static uint8_t get_rtc_register(int reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static int rtc_updating(void)
{
    outb(0x70, 0x0A);
    return (inb(0x71) & 0x80);
}

void get_rtc_time(uint8_t *hour, uint8_t *min, uint8_t *sec)
{
    while (rtc_updating())
        ;
    *sec = get_rtc_register(0x00);
    *min = get_rtc_register(0x02);
    *hour = get_rtc_register(0x04);

    uint8_t registerB = get_rtc_register(0x0B);
    if (!(registerB & 0x04))
    {
        *sec = ((*sec / 16) * 10) + (*sec % 16);
        *min = ((*min / 16) * 10) + (*min % 16);
        *hour = ((((*hour & 0x7F) / 16) * 10) + ((*hour & 0x7F) % 16)) | (*hour & 0x80);
    }
}

void get_rtc_date(uint8_t *day, uint8_t *month, uint32_t *year)
{
    while (rtc_updating())
        ;
    *day = get_rtc_register(0x07);
    *month = get_rtc_register(0x08);
    *year = get_rtc_register(0x09);

    uint8_t registerB = get_rtc_register(0x0B);
    if (!(registerB & 0x04))
    {
        *day = ((*day / 16) * 10) + (*day % 16);
        *month = ((*month / 16) * 10) + (*month % 16);
        *year = ((*year / 16) * 10) + (*year % 16);
    }
    *year += 2000;
}

/* ===================== PCI Bus Enumerator ===================== */
static uint32_t pci_read_config(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset)
{
    uint32_t address = (uint32_t)((bus << 16) | (slot << 11) | (func << 8) | (offset & 0xFC) | ((uint32_t)0x80000000));
    outl(0xCF8, address);
    return inl(0xCFC);
}

void pci_scan(void)
{
    orbit_print("Scanning PCI Bus Devices...\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    for (uint16_t bus = 0; bus < 256; bus++)
    {
        for (uint8_t slot = 0; slot < 32; slot++)
        {
            uint32_t val = pci_read_config((uint8_t)bus, slot, 0, 0);
            uint16_t vendor = val & 0xFFFF;
            uint16_t device = (val >> 16) & 0xFFFF;

            if (vendor != 0xFFFF)
            {
                char bus_str[16], slot_str[16], vendor_str[16], dev_str[16];
                u64_to_str(bus, bus_str);
                u64_to_str(slot, slot_str);
                hex_to_str(vendor, vendor_str);
                hex_to_str(device, dev_str);

                orbit_print(" Bus ", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
                orbit_print(bus_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
                orbit_print(" Slot ", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
                orbit_print(slot_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
                orbit_print(" -> Vendor: ", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
                orbit_print(vendor_str, VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
                orbit_print(" Device: ", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
                orbit_print(dev_str, VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
                orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            }
        }
    }
}

/* Find the first PCI display-class (0x03) device and return its
 * vendor:device and BAR0. Returns 1 if found. */
static int pci_find_display_device(uint16_t *out_vendor, uint16_t *out_device, uint32_t *out_bar0)
{
    for (uint16_t bus = 0; bus < 256; bus++)
    {
        for (uint8_t slot = 0; slot < 32; slot++)
        {
            uint32_t val = pci_read_config((uint8_t)bus, slot, 0, 0);
            uint16_t vendor = val & 0xFFFF;
            if (vendor == 0xFFFF)
                continue;
            uint32_t classreg = pci_read_config((uint8_t)bus, slot, 0, 0x08);
            uint8_t base_class = (classreg >> 24) & 0xFF;
            if (base_class == 0x03) /* Display controller */
            {
                *out_vendor = vendor;
                *out_device = (val >> 16) & 0xFFFF;
                *out_bar0 = pci_read_config((uint8_t)bus, slot, 0, 0x10) & 0xFFFFFFF0;
                return 1;
            }
        }
    }
    return 0;
}

/* ===================== VESA/Bochs Graphics (real detection + mapping) ===================== */
/* Bochs/QEMU "std VGA" and virtio/vmware devices expose a linear
 * framebuffer via a PCI BAR and (for Bochs VBE) a simple index/data
 * I/O port interface — no real-mode VBE BIOS call needed. This is
 * what QEMU's default -vga std device speaks, so it's genuinely
 * testable, unlike the original code which just filled a struct and
 * wrote past a 64KB VGA window. If no such device is found, GUI mode
 * is cleanly disabled instead of corrupting memory. */
#define VBE_DISPI_IOPORT_INDEX 0x01CE
#define VBE_DISPI_IOPORT_DATA 0x01CF
#define VBE_DISPI_INDEX_ID 0
#define VBE_DISPI_INDEX_XRES 1
#define VBE_DISPI_INDEX_YRES 2
#define VBE_DISPI_INDEX_BPP 3
#define VBE_DISPI_INDEX_ENABLE 4
#define VBE_DISPI_INDEX_VIRT_WIDTH 6
#define VBE_DISPI_INDEX_VIRT_HEIGHT 7
#define VBE_DISPI_ENABLED 0x01
#define VBE_DISPI_LFB_ENABLED 0x40
#define VBE_DISPI_NOCLEARMEM 0x80

static void vbe_write(uint16_t index, uint16_t value)
{
    outw(VBE_DISPI_IOPORT_INDEX, index);
    outw(VBE_DISPI_IOPORT_DATA, value);
}

static uint16_t vbe_read(uint16_t index)
{
    outw(VBE_DISPI_IOPORT_INDEX, index);
    return inw(VBE_DISPI_IOPORT_DATA);
}

void init_vbe_graphics(void)
{
    uint16_t vendor = 0, device = 0;
    uint32_t bar0 = 0;

    if (!pci_find_display_device(&vendor, &device, &bar0) || bar0 == 0)
    {
        serial_print("[GFX] No PCI display device found; GUI mode disabled.\n");
        gfx_available = 0;
        return;
    }

    /* Probe the Bochs VBE DISPI ID register; a sane response confirms
     * the index/data port interface actually exists on this device. */
    uint16_t id = vbe_read(VBE_DISPI_INDEX_ID);
    if (id < 0xB0C0)
    {
        char idstr[16];
        hex_to_str(id, idstr);
        serial_print("[GFX] Display device found but no Bochs VBE DISPI interface (id=");
        serial_print(idstr);
        serial_print("); GUI mode disabled.\n");
        gfx_available = 0;
        return;
    }

    /* IMPORTANT: we do NOT switch the display into graphics mode here.
     * Actually writing VBE_DISPI_INDEX_ENABLE immediately swaps the
     * device out of standard VGA text mode, which would silently hide
     * the boot-time text shell (its writes to 0xB8000 keep happening,
     * they just stop being scanned out). We only detect + map the LFB
     * at boot; the mode switch itself happens in launch_gui_mode(),
     * i.e. only when the user actually runs `gui`. */

    /* Map the real physical LFB (wherever the BAR says it is) into a
     * dedicated kernel virtual window, one page at a time. */
    uint32_t fb_bytes = (uint32_t)GFX_WIDTH * GFX_HEIGHT * (GFX_BPP / 8);
    uint32_t fb_pages = (fb_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    uint32_t fb_virt_base = 0xE0000000;

    for (uint32_t i = 0; i < fb_pages; i++)
    {
        paging_map_page(fb_virt_base + i * PAGE_SIZE, bar0 + i * PAGE_SIZE,
                        PAGE_PRESENT | PAGE_WRITABLE);
    }

    gfx_framebuffer = (uint32_t *)(uintptr_t)fb_virt_base;
    gfx_fb_width = GFX_WIDTH;
    gfx_fb_height = GFX_HEIGHT;
    gfx_available = 1;
    init_theme(1);

    char vstr[16], dstr[16], barstr[16];
    hex_to_str(vendor, vstr);
    hex_to_str(device, dstr);
    hex_to_str(bar0, barstr);
    serial_print("[GFX] Bochs VBE LFB active: vendor=");
    serial_print(vstr);
    serial_print(" device=");
    serial_print(dstr);
    serial_print(" phys=");
    serial_print(barstr);
    serial_print(" mapped at 0xE0000000, 1024x768x32.\n");
}

static inline void vbe_put_pixel(int x, int y, uint32_t color)
{
    if (gfx_available && x >= 0 && (uint32_t)x < gfx_fb_width && y >= 0 && (uint32_t)y < gfx_fb_height)
    {
        gfx_framebuffer[(uint32_t)y * gfx_fb_width + (uint32_t)x] = color;
    }
}

/* ===================== BDF / Vector Dynamic Font Engine ===================== */
void render_bdf_glyph(int x, int y, char c, uint32_t color, int scale)
{
    static const uint8_t font_8x8_basic[128][8] = {
        ['A'] = {0x18, 0x3C, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x00},
        ['B'] = {0x7C, 0x66, 0x66, 0x7C, 0x66, 0x66, 0x7C, 0x00},
        ['C'] = {0x3C, 0x66, 0x06, 0x06, 0x06, 0x66, 0x3C, 0x00},
        ['O'] = {0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00},
        ['S'] = {0x3C, 0x66, 0x06, 0x3C, 0x60, 0x66, 0x3C, 0x00}};

    uint8_t glyph_idx = (uint8_t)c;
    if (glyph_idx >= 128)
        return;
    for (int row = 0; row < 8; row++)
    {
        uint8_t bits = font_8x8_basic[glyph_idx][row];
        for (int col = 0; col < 8; col++)
        {
            if (bits & (1 << (7 - col)))
            {
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++)
                        vbe_put_pixel(x + col * scale + sx, y + row * scale + sy, color);
            }
        }
    }
}

/* ===================== Window Compositor with Alpha-Blending ===================== */
static uint32_t alpha_blend(uint32_t src_color, uint32_t dst_color, uint8_t alpha)
{
    uint8_t src_r = (src_color >> 16) & 0xFF;
    uint8_t src_g = (src_color >> 8) & 0xFF;
    uint8_t src_b = src_color & 0xFF;

    uint8_t dst_r = (dst_color >> 16) & 0xFF;
    uint8_t dst_g = (dst_color >> 8) & 0xFF;
    uint8_t dst_b = dst_color & 0xFF;

    uint8_t out_r = (src_r * alpha + dst_r * (255 - alpha)) / 255;
    uint8_t out_g = (src_g * alpha + dst_g * (255 - alpha)) / 255;
    uint8_t out_b = (src_b * alpha + dst_b * (255 - alpha)) / 255;

    return (out_r << 16) | (out_g << 8) | out_b;
}

window_t *create_window(int x, int y, int w, int h, const char *title, uint8_t alpha)
{
    window_t *win = (window_t *)kmalloc(sizeof(window_t));
    if (!win)
        return NULL;
    win->id = task_count;
    win->x = x;
    win->y = y;
    win->width = w;
    win->height = h;
    strcpy(win->title, title);
    win->alpha = alpha;
    win->is_focused = 1;
    win->framebuffer = (uint32_t *)kmalloc((size_t)w * h * sizeof(uint32_t));
    if (!win->framebuffer)
    {
        kfree(win);
        return NULL;
    }

    for (int i = 0; i < w * h; i++)
        win->framebuffer[i] = active_theme.widget_bg;

    for (int wy = 0; wy < 25 && wy < h; wy++)
    {
        uint32_t grad_color = alpha_blend(active_theme.titlebar_gradient_end,
                                          active_theme.titlebar_gradient_start, (uint8_t)((wy * 255) / 25));
        for (int wx = 0; wx < w; wx++)
            win->framebuffer[wy * w + wx] = grad_color;
    }

    win->next = window_list_head;
    window_list_head = win;
    return win;
}

void compositor_render(void)
{
    if (!gfx_available)
        return;

    /* Compose directly into the LFB. A malloc'd back-buffer the size
     * of the whole screen would be another 3MB heap allocation on top
     * of a 1MB heap — instead we blend straight into VRAM, which is
     * simpler and correctly bounded by gfx_fb_width/height everywhere. */
    for (uint32_t i = 0; i < gfx_fb_width * gfx_fb_height; i++)
        gfx_framebuffer[i] = active_theme.bg_color;

    window_t *curr = window_list_head;
    while (curr)
    {
        for (int wy = 0; wy < curr->height; wy++)
        {
            for (int wx = 0; wx < curr->width; wx++)
            {
                int screen_x = curr->x + wx;
                int screen_y = curr->y + wy;
                if (screen_x >= 0 && (uint32_t)screen_x < gfx_fb_width &&
                    screen_y >= 0 && (uint32_t)screen_y < gfx_fb_height)
                {
                    uint32_t src = curr->framebuffer[wy * curr->width + wx];
                    uint32_t dst = gfx_framebuffer[(uint32_t)screen_y * gfx_fb_width + (uint32_t)screen_x];
                    gfx_framebuffer[(uint32_t)screen_y * gfx_fb_width + (uint32_t)screen_x] =
                        alpha_blend(src, dst, curr->alpha);
                }
            }
        }
        for (int i = 0; curr->title[i] != '\0' && i < 20; i++)
            render_bdf_glyph(curr->x + 6 + i * 9, curr->y + 8, curr->title[i], 0x00FFFFFF, 1);
        curr = curr->next;
    }

    for (int cy = 0; cy < 16; cy++)
    {
        for (int cx = 0; cx < 16; cx++)
        {
            uint32_t cursor_pixel = MOUSE_CURSOR_RGBA[cy][cx];
            if (cursor_pixel != 0)
            {
                uint8_t alpha = (cursor_pixel >> 24) & 0xFF;
                if (alpha > 0)
                {
                    int px = mouse_x * (int)(gfx_fb_width / VGA_WIDTH) + cx;
                    int py = mouse_y * (int)(gfx_fb_height / VGA_HEIGHT) + cy;
                    if (px >= 0 && (uint32_t)px < gfx_fb_width && py >= 0 && (uint32_t)py < gfx_fb_height)
                    {
                        uint32_t dst = gfx_framebuffer[(uint32_t)py * gfx_fb_width + (uint32_t)px];
                        gfx_framebuffer[(uint32_t)py * gfx_fb_width + (uint32_t)px] =
                            alpha_blend(cursor_pixel & 0x00FFFFFF, dst, alpha);
                    }
                }
            }
        }
    }
}

void launch_gui_mode(void)
{
    if (!gfx_available)
    {
        orbit_print("No linear framebuffer available (no Bochs VBE display device found) -\n",
                    VGA_COLOR_RED, VGA_COLOR_BLACK);
        orbit_print("GUI mode needs QEMU/Bochs '-vga std' (the default). Skipping.\n",
                    VGA_COLOR_RED, VGA_COLOR_BLACK);
        return;
    }

    orbit_print("Switching to 1024x768x32 linear framebuffer mode...\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    /* This is the actual mode switch, deferred from init_vbe_graphics()
     * (see the note there) until the user asks for it. From this point
     * the VGA text console is no longer scanned out - only serial and
     * the graphical compositor below are visible. */
    vbe_write(VBE_DISPI_INDEX_ENABLE, 0);
    vbe_write(VBE_DISPI_INDEX_XRES, GFX_WIDTH);
    vbe_write(VBE_DISPI_INDEX_YRES, GFX_HEIGHT);
    vbe_write(VBE_DISPI_INDEX_BPP, GFX_BPP);
    vbe_write(VBE_DISPI_INDEX_VIRT_WIDTH, GFX_WIDTH);
    vbe_write(VBE_DISPI_INDEX_VIRT_HEIGHT, GFX_HEIGHT);
    vbe_write(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED);

    int w1 = 400, h1 = 300;
    int w2 = 350, h2 = 250;
    int x1 = ((int)gfx_fb_width - w1) / 2 - 60;
    int y1 = ((int)gfx_fb_height - h1) / 2 - 40;
    int x2 = ((int)gfx_fb_width - w2) / 2 + 60;
    int y2 = ((int)gfx_fb_height - h2) / 2 + 40;

    create_window(x1, y1, w1, h1, "OrbitOSMicro Terminal", 220);
    create_window(x2, y2, w2, h2, "System Diagnostics Widget", 180);

    compositor_render();
    serial_print("[GUI Window Compositor] Rendered Multi-Window Alpha-Blended Scene.\n");
    orbit_print("GUI compositor rendered to the linear framebuffer.\n", VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
}

/* ===================== ATA PIO Disk Driver (28-bit LBA, primary master) ===================== */
#define ATA_IO_BASE 0x1F0
#define ATA_DATA (ATA_IO_BASE + 0)
#define ATA_ERROR (ATA_IO_BASE + 1)
#define ATA_SECCOUNT (ATA_IO_BASE + 2)
#define ATA_LBA_LOW (ATA_IO_BASE + 3)
#define ATA_LBA_MID (ATA_IO_BASE + 4)
#define ATA_LBA_HIGH (ATA_IO_BASE + 5)
#define ATA_DRIVE (ATA_IO_BASE + 6)
#define ATA_STATUS (ATA_IO_BASE + 7)
#define ATA_COMMAND (ATA_IO_BASE + 7)

#define ATA_SR_BSY 0x80
#define ATA_SR_DRQ 0x08
#define ATA_SR_ERR 0x01

static int ata_wait_bsy_clear(void)
{
    for (uint32_t timeout = 0; timeout < 1000000; timeout++)
    {
        if (!(inb(ATA_STATUS) & ATA_SR_BSY))
            return 1;
    }
    return 0;
}

static int ata_wait_drq(void)
{
    for (uint32_t timeout = 0; timeout < 1000000; timeout++)
    {
        uint8_t status = inb(ATA_STATUS);
        if (status & ATA_SR_ERR)
            return 0;
        if (status & ATA_SR_DRQ)
            return 1;
    }
    return 0;
}

void init_ata_driver(void)
{
    outb(ATA_DRIVE, 0xA0); /* select master drive */
    io_wait();
    uint8_t status = inb(ATA_STATUS);
    if (status == 0xFF || status == 0x00)
    {
        serial_print("[ATA] No primary master drive detected (status=0xFF/0x00).\n");
        ata_present = 0;
        return;
    }
    /* IDENTIFY */
    outb(ATA_LBA_LOW, 0);
    outb(ATA_LBA_MID, 0);
    outb(ATA_LBA_HIGH, 0);
    outb(ATA_COMMAND, 0xEC);
    status = inb(ATA_STATUS);
    if (status == 0)
    {
        serial_print("[ATA] IDENTIFY returned 0; no drive present.\n");
        ata_present = 0;
        return;
    }
    if (!ata_wait_bsy_clear())
    {
        serial_print("[ATA] IDENTIFY timed out.\n");
        ata_present = 0;
        return;
    }
    if (!ata_wait_drq())
    {
        serial_print("[ATA] IDENTIFY: drive reported error, treating as absent.\n");
        ata_present = 0;
        return;
    }
    for (int i = 0; i < 256; i++)
        inw(ATA_DATA); /* discard IDENTIFY data; we only need presence + PIO */

    ata_present = 1;
    serial_print("[ATA] Primary master disk present; PIO28 read/write online.\n");
    init_ahci_driver();
}

int ata_read_sector(uint32_t lba, void *buffer)
{
    if (!ata_present)
        return 0;
    if (!ata_wait_bsy_clear())
        return 0;

    outb(ATA_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
    outb(ATA_SECCOUNT, 1);
    outb(ATA_LBA_LOW, (uint8_t)(lba & 0xFF));
    outb(ATA_LBA_MID, (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_COMMAND, 0x20); /* READ SECTORS */

    if (!ata_wait_bsy_clear() || !ata_wait_drq())
        return 0;

    uint16_t *buf16 = (uint16_t *)buffer;
    for (int i = 0; i < 256; i++)
        buf16[i] = inw(ATA_DATA);
    return 1;
}

int ata_write_sector(uint32_t lba, const void *buffer)
{
    if (!ata_present)
        return 0;
    if (!ata_wait_bsy_clear())
        return 0;

    outb(ATA_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
    outb(ATA_SECCOUNT, 1);
    outb(ATA_LBA_LOW, (uint8_t)(lba & 0xFF));
    outb(ATA_LBA_MID, (uint8_t)((lba >> 8) & 0xFF));
    outb(ATA_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
    outb(ATA_COMMAND, 0x30); /* WRITE SECTORS */

    if (!ata_wait_bsy_clear() || !ata_wait_drq())
        return 0;

    const uint16_t *buf16 = (const uint16_t *)buffer;
    for (int i = 0; i < 256; i++)
        outw(ATA_DATA, buf16[i]);

    outb(ATA_COMMAND, 0xE7); /* CACHE FLUSH */
    ata_wait_bsy_clear();
    return 1;
}

/* ===================== Disk-backed MicroFS ===================== */
/* On-disk layout (512-byte sectors):
 *   LBA 0..7   : metadata (magic + per-file name/size/used)
 *   LBA 8+     : file content, 8 sectors (4096B = MAX_FILE_SIZE) per slot
 * This is what actually makes `ls`/`cat`/`write` survive a reboot,
 * unlike the original which only ever touched a RAM array. */
#define FS_MAGIC 0x5442524Fu /* 'ORBT' */
#define FS_META_LBA 0
#define FS_META_SECTORS 8
#define FS_SECTORS_PER_FILE (MAX_FILE_SIZE / 512)
#define FS_DATA_START_LBA (FS_META_LBA + FS_META_SECTORS)

typedef struct
{
    char name[MAX_FILENAME];
    uint32_t size;
    uint8_t used;
    uint8_t _pad[3];
} __attribute__((packed)) fs_meta_entry_t;

static void seed_default_files(void)
{
    for (int i = 0; i < MAX_FILES; i++)
        vfs_files[i].used = 0;

    strcpy(vfs_files[0].name, "readme.txt");
    strcpy(vfs_files[0].content,
           "Welcome to OrbitOSMicro MicroFS!\nThis file lives on the ATA disk now, "
           "not just RAM - it survives a reboot.\nType 'help' for commands.\n");
    vfs_files[0].size = strlen(vfs_files[0].content);
    vfs_files[0].used = 1;

    strcpy(vfs_files[1].name, "app.orbit");
    orbit_header_t header;
    header.magic[0] = ORBIT_MAGIC_0;
    header.magic[1] = ORBIT_MAGIC_1;
    header.magic[2] = ORBIT_MAGIC_2;
    header.version = 1;
    header.entry_point = sizeof(orbit_header_t);
    header.code_size = 1;

    uint8_t *dest = (uint8_t *)vfs_files[1].content;
    memcpy(dest, &header, sizeof(orbit_header_t));
    dest[sizeof(orbit_header_t)] = 0xC3; /* x86 RET */
    vfs_files[1].size = sizeof(orbit_header_t) + 1;
    vfs_files[1].used = 1;
}

void fs_save_to_disk(void)
{
    if (!ata_present)
        return;

    uint8_t meta_buf[FS_META_SECTORS * 512];
    memset(meta_buf, 0, sizeof(meta_buf));
    *(uint32_t *)meta_buf = FS_MAGIC;

    fs_meta_entry_t *entries = (fs_meta_entry_t *)(meta_buf + 4);
    for (int i = 0; i < MAX_FILES; i++)
    {
        strcpy(entries[i].name, vfs_files[i].used ? vfs_files[i].name : "");
        entries[i].size = (uint32_t)vfs_files[i].size;
        entries[i].used = vfs_files[i].used;
    }

    for (int s = 0; s < FS_META_SECTORS; s++)
        ata_write_sector(FS_META_LBA + s, meta_buf + s * 512);

    for (int i = 0; i < MAX_FILES; i++)
    {
        if (!vfs_files[i].used)
            continue;
        uint32_t base_lba = FS_DATA_START_LBA + (uint32_t)i * FS_SECTORS_PER_FILE;
        for (int s = 0; s < FS_SECTORS_PER_FILE; s++)
            ata_write_sector(base_lba + s, vfs_files[i].content + s * 512);
    }
}

void fs_load_from_disk(void)
{
    if (!ata_present)
    {
        serial_print("[FS] No disk; using RAM-only MicroFS (won't persist).\n");
        seed_default_files();
        return;
    }

    uint8_t meta_buf[FS_META_SECTORS * 512];
    for (int s = 0; s < FS_META_SECTORS; s++)
    {
        if (!ata_read_sector(FS_META_LBA + s, meta_buf + s * 512))
        {
            serial_print("[FS] Disk read failed; falling back to RAM-only MicroFS.\n");
            seed_default_files();
            return;
        }
    }

    uint32_t magic = *(uint32_t *)meta_buf;
    if (magic != FS_MAGIC)
    {
        serial_print("[FS] Fresh/unformatted disk detected; formatting with default files.\n");
        seed_default_files();
        fs_save_to_disk();
        return;
    }

    fs_meta_entry_t *entries = (fs_meta_entry_t *)(meta_buf + 4);
    for (int i = 0; i < MAX_FILES; i++)
    {
        vfs_files[i].used = entries[i].used;
        vfs_files[i].size = entries[i].size;
        if (entries[i].used)
        {
            strcpy(vfs_files[i].name, entries[i].name);
            uint32_t base_lba = FS_DATA_START_LBA + (uint32_t)i * FS_SECTORS_PER_FILE;
            for (int s = 0; s < FS_SECTORS_PER_FILE; s++)
                ata_read_sector(base_lba + s, vfs_files[i].content + s * 512);
        }
    }
    serial_print("[FS] MicroFS loaded from disk.\n");
}

static vfs_file_t *find_file(const char *name)
{
    for (int i = 0; i < MAX_FILES; i++)
    {
        if (vfs_files[i].used && strcmp(vfs_files[i].name, name) == 0)
            return &vfs_files[i];
    }
    return NULL;
}

static vfs_file_t *find_free_slot(void)
{
    for (int i = 0; i < MAX_FILES; i++)
        if (!vfs_files[i].used)
            return &vfs_files[i];
    return NULL;
}

/* ===================== ELF32 Loader (maps segments at their real vaddrs) ===================== */
/* The original loaded PT_LOAD bytes into arbitrary kmalloc() memory
 * and never even called the entry point. That's not "running" a
 * program - if the code contains any absolute address (a string
 * pointer, a jump table), it would corrupt memory or crash, because
 * it wasn't loaded where it was linked to run. This version actually
 * maps each segment at its p_vaddr via the real paging system and
 * copies the bytes there before executing.
 *
 * Honesty note: entry is invoked with a direct ring-0 call, not a
 * fully isolated ring-3 process (no per-process page directory, no
 * fork/exit). That's a materially bigger project (see the roadmap).
 * What's fixed here is real: the code now actually executes from the
 * address it was linked for. */
void elf_load_executable(const char *filename)
{
    vfs_file_t *file = find_file(filename);
    if (!file)
    {
        orbit_print("ELF Loader Error: Executable file not found.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        return;
    }

    elf32_ehdr_t *ehdr = (elf32_ehdr_t *)file->content;
    if (ehdr->e_ident[0] != ELF_MAGIC0 || ehdr->e_ident[1] != ELF_MAGIC1 ||
        ehdr->e_ident[2] != ELF_MAGIC2 || ehdr->e_ident[3] != ELF_MAGIC3)
    {
        orbit_print("ELF Loader Error: Invalid ELF magic header.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        return;
    }
    if (ehdr->e_phoff == 0 || ehdr->e_phnum == 0)
    {
        orbit_print("ELF Loader Error: No program headers.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        return;
    }

    elf32_phdr_t *phdr = (elf32_phdr_t *)(file->content + ehdr->e_phoff);
    int mapped_any = 0;
    for (int i = 0; i < ehdr->e_phnum; i++)
    {
        if (phdr[i].p_type != PT_LOAD)
            continue;

        uint32_t vaddr_start = phdr[i].p_vaddr & 0xFFFFF000;
        uint32_t vaddr_end = (phdr[i].p_vaddr + phdr[i].p_memsz + PAGE_SIZE - 1) & 0xFFFFF000;

        for (uint32_t va = vaddr_start; va < vaddr_end; va += PAGE_SIZE)
        {
            uint32_t phys = pmm_alloc_frame();
            if (!phys)
            {
                orbit_print("ELF Loader Error: Out of physical memory.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
                return;
            }
            paging_map_page(va, phys, PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER);
        }

        uint8_t *dst = (uint8_t *)(uintptr_t)phdr[i].p_vaddr;
        uint8_t *src = (uint8_t *)file->content + phdr[i].p_offset;
        for (uint32_t j = 0; j < phdr[i].p_filesz; j++)
            dst[j] = src[j];
        for (uint32_t j = phdr[i].p_filesz; j < phdr[i].p_memsz; j++)
            dst[j] = 0; /* zero .bss tail */
        mapped_any = 1;
    }

    if (!mapped_any)
    {
        orbit_print("ELF Loader Error: No PT_LOAD segments found.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        return;
    }

    orbit_print("ELF32: segments mapped at their linked addresses. Executing entry point...\n",
                VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
    serial_print("[ELF] Jumping to entry point (ring 0 call).\n");

    void (*entry)(void) = (void (*)(void))(uintptr_t)ehdr->e_entry;
    entry();

    orbit_print("ELF binary returned to kernel.\n", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
}

/* ===================== Dynamic .orbit Executable Loader ===================== */
/* .orbit is a tiny custom flat-binary format: 3-byte magic + version +
 * entry offset + code size, loaded into freshly kmalloc'd memory and
 * called directly. Since it's position-independent by construction
 * (no absolute vaddrs baked in — see app.orbit's single RET byte),
 * running it via a plain function pointer is legitimate as-is. */
void execute_orbit_binary(const char *filename)
{
    vfs_file_t *file = find_file(filename);
    if (!file)
    {
        orbit_print("Error: Executable file not found.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        return;
    }

    orbit_header_t *hdr = (orbit_header_t *)file->content;
    if (hdr->magic[0] != ORBIT_MAGIC_0 || hdr->magic[1] != ORBIT_MAGIC_1 || hdr->magic[2] != ORBIT_MAGIC_2)
    {
        orbit_print("Error: Invalid .orbit binary header format.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        return;
    }

    void *program_mem = kmalloc(hdr->code_size);
    if (!program_mem)
    {
        orbit_print("Error: Out of memory for process allocation.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        return;
    }

    uint8_t *code_src = (uint8_t *)file->content + hdr->entry_point;
    memcpy(program_mem, code_src, hdr->code_size);

    orbit_print("Executing custom binary '", VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
    orbit_print(filename, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    orbit_print("'...\n", VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);

    serial_print("[ORBIT BINARY ENGINE] Launching process executable.\n");
    void (*entry)(void) = (void (*)(void))program_mem;
    entry();

    orbit_print("Binary process completed successfully.\n", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
    kfree(program_mem);
}

/* ===================== Storage / Network detection (honest stubs) ===================== */
/* These intentionally do NOT claim to be "operational" the way the
 * original code did. They detect real hardware over real PCI config
 * space, but do not implement AHCI command-list DMA or an E1000 TX/RX
 * ring — that's a genuinely separate, large driver each. Rather than
 * print a comforting lie, they report exactly what they checked. */
void init_ahci_driver(void)
{
    uint32_t val = pci_read_config(0, 3, 0, 0);
    uint16_t vendor = val & 0xFFFF;
    if (vendor != 0xFFFF)
    {
        serial_print("[AHCI] A PCI device is present at bus0/slot3, but no AHCI command-list "
                     "driver is implemented; using legacy ATA PIO for disk I/O instead.\n");
    }
    else
    {
        serial_print("[AHCI] Not present; using legacy ATA PIO for disk I/O.\n");
    }
}

void init_e1000_net(void)
{
    for (int i = 0; i < 16; i++)
        socket_table[i].state = 0;

    uint16_t vendor = 0, device = 0;
    uint32_t bar0 = 0;
    int found = 0;
    for (uint16_t bus = 0; bus < 256 && !found; bus++)
    {
        for (uint8_t slot = 0; slot < 32; slot++)
        {
            uint32_t val = pci_read_config((uint8_t)bus, slot, 0, 0);
            uint16_t v = val & 0xFFFF;
            if (v == 0xFFFF)
                continue;
            uint32_t classreg = pci_read_config((uint8_t)bus, slot, 0, 0x08);
            if (((classreg >> 24) & 0xFF) == 0x02) /* Network controller class */
            {
                vendor = v;
                device = (val >> 16) & 0xFFFF;
                bar0 = pci_read_config((uint8_t)bus, slot, 0, 0x10);
                found = 1;
                break;
            }
        }
    }

    if (found)
    {
        char vstr[16], dstr[16];
        hex_to_str(vendor, vstr);
        hex_to_str(device, dstr);
        serial_print("[NET] PCI network controller detected (vendor=");
        serial_print(vstr);
        serial_print(" device=");
        serial_print(dstr);
        serial_print("). No E1000 TX/RX ring driver is implemented yet, so `net` is "
                     "detection-only for now.\n");
        (void)bar0;
    }
    else
    {
        serial_print("[NET] No PCI network controller found.\n");
    }
}

/* SYS_SOCKET is intentionally a bookkeeping-only stub: it hands out a
 * table slot but there is no IP stack behind it to actually send or
 * receive a packet. Kept honest rather than pretending. */
int sys_socket(int domain, int type, int protocol)
{
    (void)domain;
    (void)type;
    (void)protocol;
    for (int i = 0; i < 16; i++)
    {
        if (socket_table[i].state == 0)
        {
            socket_table[i].state = 1;
            socket_table[i].local_port = 8080 + i;
            return i;
        }
    }
    return -1;
}

void init_acpi(void)
{
    /* Real ACPI (parsing RSDP/RSDT/FADT to find the real PM1a control
     * port) is out of scope here; the shell's `acpi` command uses the
     * QEMU/Bochs-specific fixed shutdown port (0xB004) which only
     * works under emulation. This just logs that fact instead of
     * silently doing nothing. */
    serial_print("[ACPI] Stub: 'acpi' shell command uses the QEMU/Bochs debug-exit shutdown "
                 "port, not real ACPI PM1a control - it will not power off real hardware.\n");
}

/* ===================== Kernel Panic ===================== */
static volatile int panic_in_progress = 0;

void kernel_panic(const char *reason, registers_t *regs)
{
    /* If we fault again while already panicking (e.g. a bad frame
     * pointer during the stack walk below), halt immediately instead
     * of recursing: exceptions aren't masked by cli, so without this
     * guard a single bad dereference here cascades into a fresh
     * kernel_panic() call on every re-fault, eating the stack one
     * frame at a time until a double/triple fault. */
    if (panic_in_progress)
    {
        serial_print("[PANIC] Re-entered kernel_panic while already panicking - halting now.\n");
        while (1)
            __asm__ __volatile__("cli; hlt");
    }
    panic_in_progress = 1;
    serial_print("\n[PANIC] ");
    serial_print(reason);
    serial_print("\n");

    orbit_print("\n=================== KERNEL PANIC ===================\n", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
    orbit_print("Reason: ", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    orbit_print(reason, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    orbit_print("\n---------------------------------------------------\n", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);

    if (regs)
    {
        char rip_str[32], rsp_str[32], rbp_str[32];
        hex_to_str(regs->eip, rip_str);
        hex_to_str(regs->esp, rsp_str);
        hex_to_str(regs->ebp, rbp_str);

        orbit_print("Instruction Pointer (IP): ", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
        orbit_print(rip_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print("\nStack Pointer (SP)      : ", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
        orbit_print(rsp_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print("\nBase Frame Pointer (BP) : ", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
        orbit_print(rbp_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print("\n---------------------------------------------------\n", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
    }

    orbit_print("Stack Trace Walker:\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    uintptr_t *ebp = regs ? (uintptr_t *)(uintptr_t)regs->ebp : NULL;
    for (int frame = 0; frame < 5 && ebp; frame++)
    {
        /* Only walk pointers that plausibly live in our own mapped
         * higher-half kernel stack; anything else (a wild/garbage
         * frame pointer) stops the walk instead of faulting again. */
        if ((uintptr_t)ebp < KERNEL_VIRTUAL_BASE || (uintptr_t)ebp > KERNEL_VIRTUAL_BASE + 0x00400000 - 8)
            break;
        uintptr_t eip = ebp[1];
        if (eip == 0)
            break;
        char frame_str[32], addr_str[32];
        u64_to_str((uint64_t)frame, frame_str);
        hex_to_str(eip, addr_str);
        orbit_print("  Frame #", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
        orbit_print(frame_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print(" -> Return Addr: ", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
        orbit_print(addr_str, VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
        orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        ebp = (uintptr_t *)ebp[0];
    }
    orbit_print("===================================================\n", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
    serial_print("[PANIC] Execution Halted.\n");

    while (1)
    {
        __asm__ __volatile__("cli; hlt");
    }
}

/* ===================== Hardware Drivers: COM1 Serial + PC Speaker ===================== */
void init_serial(void)
{
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x80);
    outb(0x3F8 + 0, 0x03);
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x03);
    outb(0x3F8 + 2, 0xC7);
    outb(0x3F8 + 4, 0x0B);
}

void serial_write(char c)
{
    while ((inb(0x3F8 + 5) & 0x20) == 0)
        ;
    outb(0x3F8, c);
}

void serial_print(const char *str)
{
    for (size_t i = 0; str[i] != '\0'; i++)
        serial_write(str[i]);
}

void play_sound(uint32_t nFrequence)
{
    uint32_t Div = 1193180 / nFrequence;
    outb(0x43, 0xb6);
    outb(0x42, (uint8_t)(Div));
    outb(0x42, (uint8_t)(Div >> 8));

    uint8_t tmp = inb(0x61);
    if (tmp != (tmp | 3))
        outb(0x61, tmp | 3);
}

void nosound(void)
{
    uint8_t tmp = inb(0x61) & 0xFC;
    outb(0x61, tmp);
}

void beep(void)
{
    play_sound(1000);
    for (volatile int i = 0; i < 5000000; i++)
        ;
    nosound();
}

/* ===================== Preemptive Kernel-Thread Scheduler ===================== */
/* Actually calls switch_task_context() now (the original never did —
 * it just reassigned current_task, so nothing's stack/registers were
 * ever really swapped). Each task gets a real initial stack frame so
 * the assembly's four pops + ret land it in task_trampoline(). */
static void task_trampoline(void)
{
    /* A freshly created task is entered via switch_task_context's raw
     * `ret` into here - NOT via iretd - so unlike a task that's been
     * interrupted and resumed before, nothing has restored EFLAGS.IF
     * for it yet. Since this trampoline is reached with interrupts
     * still disabled (we're logically still "inside" the timer ISR
     * that scheduled this task for the first time), we must re-enable
     * them explicitly here, or every interrupt in the system - timer
     * included - silently stops firing forever the first time a new
     * task starts running. */
    __asm__ __volatile__("sti");
    if (current_task && current_task->entry)
        current_task->entry();
    if (current_task)
        current_task->state = 2; /* dead */
    while (1)
        __asm__ __volatile__("hlt");
}

static task_t *task_create(void (*entry_fn)(void), uint32_t priority, const char *name)
{
    if (task_count >= MAX_TASKS)
        return NULL;
    task_t *t = &tasks[task_count];
    t->id = task_count;
    t->entry = entry_fn;
    t->priority_level = priority;
    t->ticks_used = 0;
    t->state = 0;
    strcpy(t->name, name);

    uint32_t *sp = (uint32_t *)(t->stack + sizeof(t->stack));
    *(--sp) = (uint32_t)(uintptr_t)task_trampoline; /* return address for switch_task_context's ret */
    *(--sp) = 0;                                    /* ebp */
    *(--sp) = 0;                                    /* ebx */
    *(--sp) = 0;                                    /* esi */
    *(--sp) = 0;                                    /* edi */
    t->esp = (uint32_t)(uintptr_t)sp;

    if (task_count == 0)
    {
        t->next = t;
    }
    else
    {
        t->next = tasks[0].next;
        tasks[0].next = t;
    }
    task_count++;
    return t;
}

static volatile uint32_t demo_counter_a = 0;
static volatile uint32_t demo_counter_b = 0;

static void idle_task(void)
{
    while (1)
        __asm__ __volatile__("hlt");
}

static void demo_task_a(void)
{
    while (1)
    {
        demo_counter_a++;
        for (volatile int i = 0; i < 200000; i++)
            ;
    }
}

static void demo_task_b(void)
{
    while (1)
    {
        demo_counter_b++;
        for (volatile int i = 0; i < 350000; i++)
            ;
    }
}

void init_scheduler(void)
{
    task_create(idle_task, 2, "idle");
    task_create(demo_task_a, 1, "demoA");
    task_create(demo_task_b, 1, "demoB");
    current_task = &tasks[0];
    current_task->state = 1;
    serial_print("[SCHED] Preemptive kernel-thread scheduler online with real context switching.\n");
}

/* ===================== VGA Text-Mode Terminal ===================== */
static void scroll_screen(void)
{
    for (size_t y = 0; y < VGA_HEIGHT - 1; y++)
        for (size_t x = 0; x < VGA_WIDTH; x++)
            VGA_BUFFER[y * VGA_WIDTH + x] = VGA_BUFFER[(y + 1) * VGA_WIDTH + x];

    for (size_t x = 0; x < VGA_WIDTH; x++)
        VGA_BUFFER[(VGA_HEIGHT - 1) * VGA_WIDTH + x] = (uint16_t)' ' | (uint16_t)(VGA_COLOR_WHITE << 8);

    terminal_row = VGA_HEIGHT - 1;
}

void orbit_clear_screen(vga_color_t bg)
{
    uint16_t blank = (uint16_t)' ' | (uint16_t)(bg << 8);
    for (size_t i = 0; i < VGA_WIDTH * VGA_HEIGHT; i++)
        VGA_BUFFER[i] = blank;
    terminal_row = 0;
    terminal_column = 0;
}

void orbit_put_char(char c, vga_color_t fg, vga_color_t bg)
{
    if (c == '\n')
    {
        terminal_column = 0;
        terminal_row++;
    }
    else if (c == '\b')
    {
        if (terminal_column > 0)
        {
            terminal_column--;
            VGA_BUFFER[terminal_row * VGA_WIDTH + terminal_column] = (uint16_t)' ' | (uint16_t)(bg << 8);
        }
    }
    else if (c == '\t')
    {
        terminal_column = (terminal_column + 4) & ~3;
    }
    else
    {
        uint16_t entry = (uint16_t)c | (uint16_t)(fg << 8) | (uint16_t)(bg << 12);
        VGA_BUFFER[terminal_row * VGA_WIDTH + terminal_column] = entry;
        terminal_column++;
    }

    if (terminal_column >= VGA_WIDTH)
    {
        terminal_column = 0;
        terminal_row++;
    }
    if (terminal_row >= VGA_HEIGHT)
        scroll_screen();
}

void orbit_print(const char *data, vga_color_t fg, vga_color_t bg)
{
    for (size_t i = 0; data[i] != '\0'; i++)
        orbit_put_char(data[i], fg, bg);
}

static void print_prompt(void)
{
    orbit_print("orbit@kernel", VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
    orbit_print(":~$ ", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
}

/* ===================== Tab Autocomplete ===================== */
static const char *known_commands[] = {
    "help", "clear", "echo", "color", "mem", "meminfo", "ls", "cat", "write",
    "rm", "sync", "gui", "gfxinfo", "pci", "ps", "uptime", "date", "time",
    "beep", "reboot", "acpi", "elf", "orbit", "user", "net", "history", NULL};

static void tab_complete(void)
{
    if (cmd_index == 0)
        return;
    for (int i = 0; known_commands[i] != NULL; i++)
    {
        if (strncmp(cmd_buffer, known_commands[i], cmd_index) == 0)
        {
            strcpy(cmd_buffer, known_commands[i]);
            cmd_index = strlen(cmd_buffer);
            orbit_print("\r", shell_text_color, VGA_COLOR_BLACK);
            terminal_column = 0;
            print_prompt();
            orbit_print(cmd_buffer, shell_text_color, VGA_COLOR_BLACK);
            return;
        }
    }
}

/* ===================== Shell Command Dispatcher ===================== */
static void print_help(void)
{
    orbit_print("OrbitOSMicro Shell - available commands:\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
    const char *lines[] = {
        " help              - show this list",
        " clear             - clear the screen",
        " echo <text>       - print text",
        " color <name>      - red/green/cyan/yellow/reset shell text color",
        " mem / meminfo     - heap + physical frame allocator stats",
        " ls                - list files (disk-backed MicroFS)",
        " cat <file>        - print a file's contents",
        " write <f> <text>  - create/overwrite a file, then save to disk",
        " rm <file>         - delete a file, then save to disk",
        " sync              - force-save the in-memory MicroFS to disk",
        " gui               - launch the window compositor demo",
        " gfxinfo           - show detected graphics device status",
        " pci               - scan and list PCI devices",
        " ps                - list scheduler tasks and their tick counts",
        " uptime            - PIT tick count",
        " date / time       - RTC date/time",
        " beep              - PC speaker beep",
        " elf <file>        - load+execute an ELF32 file from MicroFS",
        " orbit <file>      - load+execute a .orbit flat binary",
        " user              - demonstrate a ring-3 (user mode) entry",
        " net               - show detected network controller status",
        " acpi              - QEMU/Bochs shutdown (not real ACPI - see help)",
        " history           - show command history",
        " reboot            - triple-fault reboot",
        NULL};
    for (int i = 0; lines[i] != NULL; i++)
    {
        orbit_print(lines[i], VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    }
}

static void execute_command(void)
{
    if (cmd_index == 0)
        return;

    cmd_buffer[cmd_index] = '\0';

    if (history_count < MAX_HISTORY)
    {
        strcpy(history[history_count], cmd_buffer);
        history_count++;
    }
    else
    {
        for (int i = 1; i < MAX_HISTORY; i++)
            strcpy(history[i - 1], history[i]);
        strcpy(history[MAX_HISTORY - 1], cmd_buffer);
    }

    if (strcmp(cmd_buffer, "help") == 0)

    {
        print_help();
    }
    else if (strcmp(cmd_buffer, "clear") == 0)
    {
        orbit_clear_screen(VGA_COLOR_BLACK);
    }
    else if (strncmp(cmd_buffer, "echo ", 5) == 0)
    {
        orbit_print(cmd_buffer + 5, shell_text_color, VGA_COLOR_BLACK);
        orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    }
    else if (strncmp(cmd_buffer, "color ", 6) == 0)
    {
        char *arg = cmd_buffer + 6;
        if (strcmp(arg, "red") == 0)
            shell_text_color = VGA_COLOR_LIGHT_RED;
        else if (strcmp(arg, "green") == 0)
            shell_text_color = VGA_COLOR_LIGHT_GREEN;
        else if (strcmp(arg, "cyan") == 0)
            shell_text_color = VGA_COLOR_LIGHT_CYAN;
        else if (strcmp(arg, "yellow") == 0)
            shell_text_color = VGA_COLOR_YELLOW;
        else if (strcmp(arg, "reset") == 0)
            shell_text_color = VGA_COLOR_WHITE;
        orbit_print("Shell text color updated.\n", shell_text_color, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "mem") == 0 || strcmp(cmd_buffer, "meminfo") == 0)
    {
        size_t used = heap_get_used();
        char used_str[32], total_str[32], pf_str[32], pt_str[32];
        u64_to_str(used, used_str);
        u64_to_str(HEAP_SIZE, total_str);
        u64_to_str(pmm_frames_free(), pf_str);
        u64_to_str(pmm_frames_total(), pt_str);

        orbit_print("Kernel Heap: ", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
        orbit_print(used_str, shell_text_color, VGA_COLOR_BLACK);
        orbit_print(" / ", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
        orbit_print(total_str, shell_text_color, VGA_COLOR_BLACK);
        orbit_print(" bytes used\n", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);

        orbit_print("Physical Frames: ", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
        orbit_print(pf_str, shell_text_color, VGA_COLOR_BLACK);
        orbit_print(" free / ", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
        orbit_print(pt_str, shell_text_color, VGA_COLOR_BLACK);
        orbit_print(" total (4KB each)\n", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "ls") == 0)
    {
        orbit_print("MicroFS contents (disk-backed):\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
        for (int i = 0; i < MAX_FILES; i++)
        {
            if (vfs_files[i].used)
            {
                char size_str[16];
                u64_to_str(vfs_files[i].size, size_str);
                orbit_print("  ", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
                orbit_print(vfs_files[i].name, VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
                orbit_print(" (", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
                orbit_print(size_str, VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
                orbit_print(" bytes)\n", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
            }
        }
    }
    else if (strncmp(cmd_buffer, "cat ", 4) == 0)
    {
        vfs_file_t *f = find_file(cmd_buffer + 4);
        if (f)
        {
            orbit_print(f->content, shell_text_color, VGA_COLOR_BLACK);
            orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        }
        else
        {
            orbit_print("cat: file not found.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        }
    }
    else if (strncmp(cmd_buffer, "write ", 6) == 0)
    {
        char *args = cmd_buffer + 6;
        char *space = args;
        while (*space && *space != ' ')
            space++;
        if (*space != ' ')
        {
            orbit_print("usage: write <filename> <text>\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        }
        else
        {
            *space = '\0';
            const char *text = space + 1;
            vfs_file_t *f = find_file(args);
            if (!f)
                f = find_free_slot();
            if (!f)
            {
                orbit_print("write: MicroFS is full.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
            }
            else
            {
                strcpy(f->name, args);
                size_t len = strlen(text);
                if (len >= MAX_FILE_SIZE)
                    len = MAX_FILE_SIZE - 1;
                for (size_t i = 0; i < len; i++)
                    f->content[i] = text[i];
                f->content[len] = '\0';
                f->size = len;
                f->used = 1;
                fs_save_to_disk();
                orbit_print("Saved and synced to disk.\n", VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
            }
        }
    }
    else if (strncmp(cmd_buffer, "rm ", 3) == 0)
    {
        vfs_file_t *f = find_file(cmd_buffer + 3);
        if (f)
        {
            f->used = 0;
            fs_save_to_disk();
            orbit_print("Deleted and synced to disk.\n", VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
        }
        else
        {
            orbit_print("rm: file not found.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        }
    }
    else if (strcmp(cmd_buffer, "sync") == 0)
    {
        fs_save_to_disk();
        orbit_print(ata_present ? "Synced MicroFS to disk.\n" : "No disk present; nothing to sync.\n",
                    ata_present ? VGA_COLOR_LIGHT_GREEN : VGA_COLOR_RED, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "gui") == 0)
    {
        launch_gui_mode();
    }
    else if (strcmp(cmd_buffer, "gfxinfo") == 0)
    {
        if (gfx_available)
        {
            char w[16], h[16];
            u64_to_str(gfx_fb_width, w);
            u64_to_str(gfx_fb_height, h);
            orbit_print("Graphics: ACTIVE - ", VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
            orbit_print(w, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print("x", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print(h, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print(" @ 32bpp, mapped at 0xE0000000\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        }
        else
        {
            orbit_print("Graphics: unavailable (no Bochs VBE display device detected)\n",
                        VGA_COLOR_RED, VGA_COLOR_BLACK);
        }
    }
    else if (strcmp(cmd_buffer, "pci") == 0)
    {
        pci_scan();
    }
    else if (strcmp(cmd_buffer, "ps") == 0)
    {
        orbit_print("PID  NAME    STATE     TICKS\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
        for (int i = 0; i < task_count; i++)
        {
            char id_str[16], ticks_str[16];
            u64_to_str((uint64_t)tasks[i].id, id_str);
            u64_to_str(tasks[i].ticks_used, ticks_str);
            const char *state_str = tasks[i].state == 1 ? "RUNNING" : tasks[i].state == 2 ? "DEAD   "
                                                                                          : "READY  ";
            orbit_print(" ", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print(id_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print("    ", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print(tasks[i].name, VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
            orbit_print("   ", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print(&tasks[i] == current_task ? "RUNNING" : state_str, VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
            orbit_print("   ", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print(ticks_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        }
        char a[16], b[16];
        u64_to_str(demo_counter_a, a);
        u64_to_str(demo_counter_b, b);
        orbit_print("demoA loop counter: ", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
        orbit_print(a, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print("   demoB loop counter: ", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
        orbit_print(b, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print("\n(both counters climbing on their own proves the preemptive switch is real)\n",
                    VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "uptime") == 0)
    {
        char ticks_str[32];
        u64_to_str(timer_ticks, ticks_str);
        orbit_print("System Ticks (PIT): ", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
        orbit_print(ticks_str, shell_text_color, VGA_COLOR_BLACK);
        orbit_print(" (100 Hz)\n", VGA_COLOR_LIGHT_BLUE, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "date") == 0)
    {
        uint8_t day, month;
        uint32_t year;
        get_rtc_date(&day, &month, &year);
        char d[16], m[16], y[16];
        u64_to_str(day, d);
        u64_to_str(month, m);
        u64_to_str(year, y);
        orbit_print(d, shell_text_color, VGA_COLOR_BLACK);
        orbit_print("/", shell_text_color, VGA_COLOR_BLACK);
        orbit_print(m, shell_text_color, VGA_COLOR_BLACK);
        orbit_print("/", shell_text_color, VGA_COLOR_BLACK);
        orbit_print(y, shell_text_color, VGA_COLOR_BLACK);
        orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "time") == 0)
    {
        uint8_t h, m, s;
        get_rtc_time(&h, &m, &s);
        char hs[16], ms[16], ss[16];
        u64_to_str(h, hs);
        u64_to_str(m, ms);
        u64_to_str(s, ss);
        orbit_print(hs, shell_text_color, VGA_COLOR_BLACK);
        orbit_print(":", shell_text_color, VGA_COLOR_BLACK);
        orbit_print(ms, shell_text_color, VGA_COLOR_BLACK);
        orbit_print(":", shell_text_color, VGA_COLOR_BLACK);
        orbit_print(ss, shell_text_color, VGA_COLOR_BLACK);
        orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "beep") == 0)
    {
        beep();
    }
    else if (strncmp(cmd_buffer, "elf ", 4) == 0)
    {
        elf_load_executable(cmd_buffer + 4);
    }
    else if (strncmp(cmd_buffer, "orbit ", 6) == 0)
    {
        execute_orbit_binary(cmd_buffer + 6);
    }
    else if (strcmp(cmd_buffer, "user") == 0)
    {
        uint32_t user_phys = pmm_alloc_frame();
        if (!user_phys)
        {
            orbit_print("Out of memory for Ring-3 page.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
        }
        else
        {
            uint32_t user_virt = 0x08048000;
            paging_map_page(user_virt, user_phys, PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER);
            uint8_t *code = (uint8_t *)(uintptr_t)user_virt;
            code[0] = 0xEB; /* jmp $ (safe infinite loop in Ring 3) */
            code[1] = 0xFE;

            extern uint8_t stack_top[];
            tss_entry.esp0 = (uint32_t)(uintptr_t)stack_top + KERNEL_VIRTUAL_BASE;

            orbit_print("Entering ring 3 (user mode) at 0x08048000 via IRETD...\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
            serial_print("[USER] Dropping to ring 3.\n");
            enter_user_mode(user_virt, user_virt + PAGE_SIZE - 16);
        }
    }

    else if (strcmp(cmd_buffer, "net") == 0)
    {
        init_e1000_net();
        orbit_print("See serial log for network controller detection details.\n",
                    VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "acpi") == 0)
    {
        orbit_print("Shutting down (QEMU/Bochs debug port)...\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
        outw(0xB004, 0x2000);
        orbit_print("(no ACPI-capable emulator detected; system still running)\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
    }
    else if (strcmp(cmd_buffer, "history") == 0)
    {
        for (int i = 0; i < history_count; i++)
        {
            char idx_str[8];
            u64_to_str((uint64_t)i, idx_str);
            orbit_print(" ", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print(idx_str, VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
            orbit_print("  ", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print(history[i], VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        }
    }
    else if (strcmp(cmd_buffer, "reboot") == 0)
    {
        orbit_print("Rebooting via triple fault...\n", VGA_COLOR_YELLOW, VGA_COLOR_BLACK);
        idt_ptr.limit = 0;
        idt_ptr.base = 0;
        __asm__ __volatile__("lidt %0" : : "m"(idt_ptr));
        __asm__ __volatile__("int $0x03");
    }
    else
    {
        orbit_print("Unknown command: '", VGA_COLOR_RED, VGA_COLOR_BLACK);
        orbit_print(cmd_buffer, VGA_COLOR_RED, VGA_COLOR_BLACK);
        orbit_print("'. Type 'help'.\n", VGA_COLOR_RED, VGA_COLOR_BLACK);
    }
}

/* ===================== PS/2 Mouse Driver ===================== */
static void mouse_wait(uint8_t type)
{
    uint32_t timeout = 100000;
    if (type == 0)
    {
        while (timeout--)
            if ((inb(0x64) & 1) == 1)
                return;
    }
    else
    {
        while (timeout--)
            if ((inb(0x64) & 2) == 0)
                return;
    }
}

static void mouse_write(uint8_t data)
{
    mouse_wait(1);
    outb(0x64, 0xD4);
    mouse_wait(1);
    outb(0x60, data);
}

static uint8_t mouse_read(void)
{
    mouse_wait(0);
    return inb(0x60);
}

void init_mouse(void)
{
    outb(0x64, 0xA8);
    mouse_wait(1);
    outb(0x64, 0x20);
    uint8_t status = mouse_read() | 2;
    mouse_wait(1);
    outb(0x64, 0x60);
    mouse_wait(1);
    outb(0x60, status);

    mouse_write(0xF6);
    mouse_read();
    mouse_write(0xF4);
    mouse_read();
    serial_print("[PS2] Mouse initialized (IRQ12).\n");
}

static void handle_mouse_packet(void)
{
    mouse_x += mouse_byte[1];
    mouse_y -= mouse_byte[2];
    if (mouse_x < 0)
        mouse_x = 0;
    if (mouse_x >= VGA_WIDTH)
        mouse_x = VGA_WIDTH - 1;
    if (mouse_y < 0)
        mouse_y = 0;
    if (mouse_y >= VGA_HEIGHT)
        mouse_y = VGA_HEIGHT - 1;
}

/* ===================== GDT / TSS Setup ===================== */
static void gdt_set_gate(int32_t num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran)
{
    gdt_entries[num].base_low = (base & 0xFFFF);
    gdt_entries[num].base_middle = (base >> 16) & 0xFF;
    gdt_entries[num].base_high = (base >> 24) & 0xFF;
    gdt_entries[num].limit_low = (limit & 0xFFFF);
    gdt_entries[num].granularity = (limit >> 16) & 0x0F;
    gdt_entries[num].granularity |= gran & 0xF0;
    gdt_entries[num].access = access;
}

void init_tss(void)
{
    uint32_t base = (uint32_t)(uintptr_t)&tss_entry;
    uint32_t limit = base + sizeof(tss_entry_t);
    gdt_set_gate(5, base, limit, 0xE9, 0x00);

    memset(&tss_entry, 0, sizeof(tss_entry_t));
    tss_entry.ss0 = 0x10;
    tss_entry.esp0 = 0; /* set per-entry by enter_user_mode call sites if needed */
    tss_entry.cs = 0x0B;
    tss_entry.ss = tss_entry.ds = tss_entry.es = tss_entry.fs = tss_entry.gs = 0x13;
    tss_flush();
}

void init_gdt(void)
{
    gdt_ptr.limit = (sizeof(gdt_entry_t) * 6) - 1;
    gdt_ptr.base = (uint32_t)(uintptr_t)&gdt_entries;

    gdt_set_gate(0, 0, 0, 0, 0);                /* null */
    gdt_set_gate(1, 0, 0xFFFFFFFF, 0x9A, 0xCF); /* kernel code */
    gdt_set_gate(2, 0, 0xFFFFFFFF, 0x92, 0xCF); /* kernel data */
    gdt_set_gate(3, 0, 0xFFFFFFFF, 0xFA, 0xCF); /* user code */
    gdt_set_gate(4, 0, 0xFFFFFFFF, 0xF2, 0xCF); /* user data */
    gdt_set_gate(5, 0, 0, 0, 0);                /* filled in by init_tss */

    gdt_flush((uint32_t)(uintptr_t)&gdt_ptr);
    init_tss();
}

/* ===================== IDT / PIC Setup ===================== */
static void idt_set_gate(uint8_t num, uint32_t base, uint16_t sel, uint8_t flags)
{
    idt_entries[num].base_lo = base & 0xFFFF;
    idt_entries[num].base_hi = (base >> 16) & 0xFFFF;
    idt_entries[num].sel = sel;
    idt_entries[num].always0 = 0;
    idt_entries[num].flags = flags;
}

static void pic_remap(void)
{
    outb(0x20, 0x11);
    outb(0xA0, 0x11);
    outb(0x21, 0x20); /* master PIC vector offset -> 32 */
    outb(0xA1, 0x28); /* slave PIC vector offset -> 40 */
    outb(0x21, 0x04);
    outb(0xA1, 0x02);
    outb(0x21, 0x01);
    outb(0xA1, 0x01);

    /* Mask every IRQ line we don't have a handler for. Critically,
     * this includes IRQ14/15 (ATA primary/secondary): our disk driver
     * is purely polled PIO, but a real/emulated ATA controller still
     * asserts its IRQ line on command completion regardless of
     * whether the driver waits for it. Left unmasked with no IDT
     * entry installed for vector 46/47, that IRQ becomes a #GP the
     * instant a disk command completes. Master: unmask only IRQ0
     * (timer), IRQ1 (keyboard), and IRQ2 (the cascade line - required
     * for ANY slave-PIC IRQ, like the mouse, to ever reach the CPU).
     * Slave: unmask only IRQ12 (mouse). */
    outb(0x21, 0xF8); /* 1111_1000: unmask IRQ0,1,2 only */
    outb(0xA1, 0xEF); /* 1110_1111: unmask IRQ12 only */
}

void init_idt(void)
{
    idt_ptr.limit = (sizeof(idt_entry_t) * 256) - 1;
    idt_ptr.base = (uint32_t)(uintptr_t)&idt_entries;
    memset(&idt_entries, 0, sizeof(idt_entry_t) * 256);

    pic_remap();

    idt_set_gate(0, (uint32_t)(uintptr_t)isr0, 0x08, 0x8E);
    idt_set_gate(13, (uint32_t)(uintptr_t)isr13, 0x08, 0x8E);
    idt_set_gate(14, (uint32_t)(uintptr_t)isr14, 0x08, 0x8E);
    idt_set_gate(32, (uint32_t)(uintptr_t)isr32, 0x08, 0x8E);
    idt_set_gate(33, (uint32_t)(uintptr_t)isr33, 0x08, 0x8E);
    idt_set_gate(44, (uint32_t)(uintptr_t)isr44, 0x08, 0x8E);
    idt_set_gate(128, (uint32_t)(uintptr_t)isr128, 0x08, 0xEE); /* DPL3 trap gate: int 0x80 from ring3 */

    idt_flush((uint32_t)(uintptr_t)&idt_ptr);
}

void init_pit(uint32_t frequency)
{
    uint32_t divisor = 1193180 / frequency;
    outb(0x43, 0x36);
    outb(0x40, (uint8_t)(divisor & 0xFF));
    outb(0x40, (uint8_t)((divisor >> 8) & 0xFF));
}

/* ===================== Central Interrupt Service Routine Handler ===================== */
void isr_handler(registers_t *regs)
{
    switch (regs->int_no)
    {
    case 0:
        kernel_panic("Divide by zero exception (#DE)", regs);
        break;

    case 13:
        kernel_panic("General protection fault (#GP)", regs);
        break;

    case 14:
    {
        uint32_t fault_addr = read_cr2();
        char addr_str[16];
        hex_to_str(fault_addr, addr_str);
        orbit_print("\nPage fault at address ", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        orbit_print(addr_str, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print(" (present=", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        orbit_print((regs->err_code & 0x1) ? "1" : "0", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print(" write=", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        orbit_print((regs->err_code & 0x2) ? "1" : "0", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print(" user=", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        orbit_print((regs->err_code & 0x4) ? "1" : "0", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
        orbit_print(")\n", VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        kernel_panic("Unhandled page fault (#PF) - no demand paging for this address", regs);
        break;
    }

    case 32: /* PIT timer, IRQ0 */
        timer_ticks++;
        outb(0x20, 0x20); /* EOI first: safe regardless of whether we context-switch below */
        if (current_task && current_task->next && current_task->next != current_task)
        {
            current_task->ticks_used++;
            if (current_task->ticks_used > 5)
            {
                current_task->ticks_used = 0;
                task_t *prev = current_task;
                task_t *next = current_task->next;
                if (next->state != 2) /* skip dead tasks */
                {
                    prev->state = 0;
                    current_task = next;
                    current_task->state = 1;
                    switch_task_context(&prev->esp, &current_task->esp);
                }
            }
        }
        return; /* already sent EOI above */

    case 33: /* PS/2 keyboard, IRQ1 */
    {
        uint8_t scancode = inb(0x60);
        outb(0x20, 0x20);

        if (scancode == 0xE0)
            return; /* extended scancode prefix, ignore for this simple driver */

        if (scancode & 0x80)
            return; /* key release */

        char ch = scancode_ascii[scancode & 0x7F];
        if (ch == 0)
            return;

        if (ch == '\n')
        {
            orbit_put_char('\n', shell_text_color, VGA_COLOR_BLACK);
            execute_command();
            cmd_index = 0;
            print_prompt();
        }
        else if (ch == '\b')
        {
            if (cmd_index > 0)
            {
                cmd_index--;
                orbit_put_char('\b', shell_text_color, VGA_COLOR_BLACK);
            }
        }
        else if (ch == '\t')
        {
            tab_complete();
        }
        else if (cmd_index < MAX_COMMAND_LEN - 1)
        {
            cmd_buffer[cmd_index++] = ch;
            orbit_put_char(ch, shell_text_color, VGA_COLOR_BLACK);
        }
        return;
    }

    case 44: /* PS/2 mouse, IRQ12 */
    {
        uint8_t data = inb(0x60);
        outb(0xA0, 0x20);
        outb(0x20, 0x20);

        switch (mouse_cycle)
        {
        case 0:
            mouse_byte[0] = (int8_t)data;
            if (data & 0x08)
                mouse_cycle++;
            break;
        case 1:
            mouse_byte[1] = (int8_t)data;
            mouse_cycle++;
            break;
        case 2:
            mouse_byte[2] = (int8_t)data;
            handle_mouse_packet();
            mouse_cycle = 0;
            break;
        }
        return;
    }

    case 128: /* int 0x80 syscall */
    {
        switch (regs->eax)
        {
        case 1: /* SYS_WRITE: ebx=string ptr */
            orbit_print((const char *)(uintptr_t)regs->ebx, VGA_COLOR_WHITE, VGA_COLOR_BLACK);
            break;
        case 2: /* SYS_BEEP */
            beep();
            break;
        case 3: /* SYS_SOCKET: ebx=domain, ecx=type, edx=protocol */
            sys_socket((int)regs->ebx, (int)regs->ecx, (int)regs->edx);
            break;
        case 4: /* SYS_EXIT */
            if (current_task)
                current_task->state = 2;
            break;
        case 5: /* SYS_GETPID */
            break;
        default:
            break;
        }
        return;
    }

    default:
        kernel_panic("Unhandled interrupt/exception", regs);
        break;
    }

    outb(0x20, 0x20);
    if (regs->int_no >= 40)
        outb(0xA0, 0x20);
}

/* ===================== Kernel Entry Point ===================== */
static void orbit_print_centered(const char *str, vga_color_t fg, vga_color_t bg)
{
    size_t len = strlen(str);
    if (len > 0 && str[len - 1] == '\n')
        len--;
    size_t pad = (VGA_WIDTH > len) ? (VGA_WIDTH - len) / 2 : 0;
    for (size_t i = 0; i < pad; i++)
        orbit_put_char(' ', fg, bg);
    orbit_print(str, fg, bg);
}

static void print_boot_banner(void)
{
    orbit_clear_screen(VGA_COLOR_BLACK);
    orbit_print("\n\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    orbit_print_centered(" ___       _     _ _   ___  ____  \n", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
    orbit_print_centered("/ _ \\ _ __| |__ (_) |_/ _ \\/ ___| \n", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
    orbit_print_centered("| | | | '__| '_ \\| | __| | | \\___ \\ \n", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
    orbit_print_centered("| |_| | |  | |_) | | |_| |_| |___) |\n", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
    orbit_print_centered(" \\___/|_|  |_.__/|_|\\__|\\___/|____/ \n", VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
    orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    orbit_print_centered("OrbitOSMicro - rebuilt boot chain, real paging, real disk, real scheduler.\n",
                         VGA_COLOR_WHITE, VGA_COLOR_BLACK);
    orbit_print_centered("Type 'help' for a command list.\n", VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
    orbit_print("\n", VGA_COLOR_WHITE, VGA_COLOR_BLACK);
}

void kernel_main(uint32_t magic, multiboot_info_t *mbi)
{
    init_serial();
    serial_print("\n[BOOT] OrbitOSMicro kernel_main() reached higher half.\n");

    if (magic != 0x2BADB002)
    {
        serial_print("[BOOT] WARNING: not loaded by a Multiboot1-compliant loader "
                     "(magic mismatch). Continuing anyway.\n");
    }

    /* The bootloader hands us mbi as a raw low-physical-memory pointer
     * (typically well under 1MB). We're executing in the higher-half
     * virtual mapping now, and only 0xC0000000+phys is mapped - not
     * raw low addresses - so it must be translated before use. */
    if (mbi != NULL)
        mbi = (multiboot_info_t *)((uint8_t *)mbi + KERNEL_VIRTUAL_BASE);

    init_gdt();
    serial_print("[BOOT] GDT + TSS installed.\n");

    init_idt();
    serial_print("[BOOT] IDT + PIC remap installed.\n");

    init_paging(mbi);
    init_pmm(mbi);
    init_heap();
    serial_print("[BOOT] Heap allocator online (1MB).\n");

    init_pit(100);
    init_mouse();
    serial_print("[BOOT] PIT (100Hz) + PS/2 mouse online.\n");

    init_ata_driver();
    fs_load_from_disk();

    init_scheduler();
    init_vbe_graphics();
    init_e1000_net();
    init_acpi();

    __asm__ __volatile__("sti");
    serial_print("[BOOT] Interrupts enabled. Handing off to shell.\n");

    print_boot_banner();
    print_prompt();

    while (1)
    {
        __asm__ __volatile__("hlt");
    }
}
