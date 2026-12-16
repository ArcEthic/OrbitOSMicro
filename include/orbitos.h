#ifndef ORBITOS_H
#define ORBITOS_H

#include <stdint.h>
#include <stddef.h>

/* --- Memory Architecture --- */
#define KERNEL_VIRTUAL_BASE 0xC0000000
#define VGA_ADDRESS (KERNEL_VIRTUAL_BASE + 0xB8000)

#define VGA_WIDTH 80
#define VGA_HEIGHT 25

/* Desired linear-framebuffer graphics mode. Whether this is actually
 * available depends on runtime PCI/Bochs-VBE detection - see
 * gfx_available / gfx_framebuffer below. There is NO fixed physical
 * address for this anymore: on real/emulated hardware the LFB lives
 * wherever the video BAR says it does, and we map it dynamically. */
#define GFX_WIDTH 1024
#define GFX_HEIGHT 768
#define GFX_BPP 32

#define MAX_COMMAND_LEN 128
#define MAX_FILES 32
#define MAX_FILENAME 64
#define MAX_FILE_SIZE 4096
#define MAX_HISTORY 16
#define MAX_TASKS 32

#define HEAP_SIZE (1024 * 1024) // 1 MB Dynamic Kernel Heap Space

#define ORBIT_MAGIC_0 'O'
#define ORBIT_MAGIC_1 'R'
#define ORBIT_MAGIC_2 'B'

/* Paging Flags (raw x86 PTE/PDE bit layout) */
#define PAGE_SIZE 4096
#define PAGE_PRESENT 0x1
#define PAGE_WRITABLE 0x2
#define PAGE_USER 0x4
#define PAGE_COW 0x200

/* --- Executable Architecture (ELF32) --- */
#define ELF_MAGIC0 0x7F
#define ELF_MAGIC1 'E'
#define ELF_MAGIC2 'L'
#define ELF_MAGIC3 'F'
#define PT_LOAD 1

typedef struct
{
    uint8_t e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} __attribute__((packed)) elf32_ehdr_t;

typedef struct
{
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} __attribute__((packed)) elf32_phdr_t;

typedef void (*sig_handler_t)(int);

/* --- Multiboot1 info (only the fields we actually read) --- */
typedef struct
{
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
} __attribute__((packed)) multiboot_info_t;

/* --- Virtual File System (flat MicroFS, disk-backed) --- */
#define FS_FILE 0x01
#define FS_DIRECTORY 0x02
#define FS_CHARDEVICE 0x03
#define FS_BLOCKDEVICE 0x04
#define FS_PIPE 0x05

struct vfs_node;
typedef uint32_t (*read_type_t)(struct vfs_node *, uint32_t, uint32_t, uint8_t *);
typedef uint32_t (*write_type_t)(struct vfs_node *, uint32_t, uint32_t, uint8_t *);
typedef void (*open_type_t)(struct vfs_node *);
typedef void (*close_type_t)(struct vfs_node *);

typedef struct vfs_node
{
    char name[128];
    uint32_t mask;
    uint32_t uid;
    uint32_t gid;
    uint32_t flags;
    uint32_t inode;
    uint32_t length;
    read_type_t read;
    write_type_t write;
    open_type_t open;
    close_type_t close;
    struct vfs_node *ptr;
} vfs_node_t;

typedef struct
{
    char name[MAX_FILENAME];
    char content[MAX_FILE_SIZE];
    size_t size;
    uint8_t used;
} vfs_file_t;

/* --- Task Management (real preemptive kernel-thread scheduler) --- */
typedef struct spinlock
{
    volatile uint32_t locked;
} spinlock_t;

typedef struct mutex
{
    volatile uint32_t locked;
    uint32_t owner_pid;
} mutex_t;

typedef struct pipe
{
    uint8_t buffer[1024];
    uint32_t head;
    uint32_t tail;
    mutex_t lock;
} pipe_t;

typedef struct task
{
    int id;
    uint32_t esp;
    uint8_t stack[4096] __attribute__((aligned(16)));
    void (*entry)(void);
    uint32_t priority_level; // 0: Interactive (High), 1: Standard, 2: Batch (Low)
    uint32_t ticks_used;
    uint32_t state; // 0: Ready, 1: Running, 2: Dead/Blocked
    char name[24];
    sig_handler_t signal_handlers[32];
    struct task *next;
} task_t;

/* --- Networking (headers kept for reference; stack is detection-only,
 * see honesty note on init_e1000_net) --- */
typedef struct ethernet_frame
{
    uint8_t dest_mac[6];
    uint8_t src_mac[6];
    uint16_t type;
    uint8_t payload[];
} __attribute__((packed)) ethernet_frame_t;

typedef struct ipv4_header
{
    uint8_t ihl : 4, version : 4;
    uint8_t tos;
    uint16_t len;
    uint16_t id;
    uint16_t flags_fragment;
    uint8_t ttl;
    uint8_t protocol;
    uint16_t checksum;
    uint32_t src_ip;
    uint32_t dest_ip;
} __attribute__((packed)) ipv4_header_t;

typedef struct tcp_header
{
    uint16_t src_port;
    uint16_t dest_port;
    uint32_t seq_num;
    uint32_t ack_num;
    uint16_t flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urgent;
} __attribute__((packed)) tcp_header_t;

typedef struct udp_header
{
    uint16_t src_port;
    uint16_t dest_port;
    uint16_t length;
    uint16_t checksum;
} __attribute__((packed)) udp_header_t;

/* --- GUI Compositor, Dynamic Themes & UI Toolkit --- */
typedef struct theme
{
    uint32_t bg_color;
    uint32_t titlebar_gradient_start;
    uint32_t titlebar_gradient_end;
    uint32_t border_color;
    uint32_t text_primary;
    uint32_t text_secondary;
    uint32_t widget_bg;
    uint32_t widget_active;
} theme_t;

typedef struct window
{
    int id;
    int x, y, width, height;
    uint32_t *framebuffer;
    char title[64];
    uint8_t alpha; // Alpha Blending Channel (0 = Transparent, 255 = Opaque)
    uint8_t is_focused;
    struct window *next;
} window_t;

/* --- Base System Datatypes & Structs --- */
typedef struct
{
    uint8_t magic[3];
    uint8_t version;
    uint32_t entry_point;
    uint32_t code_size;
} __attribute__((packed)) orbit_header_t;

typedef enum
{
    VGA_COLOR_BLACK = 0,
    VGA_COLOR_BLUE = 1,
    VGA_COLOR_GREEN = 2,
    VGA_COLOR_CYAN = 3,
    VGA_COLOR_RED = 4,
    VGA_COLOR_MAGENTA = 5,
    VGA_COLOR_BROWN = 6,
    VGA_COLOR_LIGHT_GREY = 7,
    VGA_COLOR_DARK_GREY = 8,
    VGA_COLOR_LIGHT_BLUE = 9,
    VGA_COLOR_LIGHT_GREEN = 10,
    VGA_COLOR_LIGHT_CYAN = 11,
    VGA_COLOR_LIGHT_RED = 12,
    VGA_COLOR_LIGHT_MAGENTA = 13,
    VGA_COLOR_YELLOW = 14,
    VGA_COLOR_WHITE = 15,
} vga_color_t;

typedef struct heap_block
{
    size_t size;
    uint8_t is_free;
    struct heap_block *next;
} heap_block_t;

struct tss_entry_struct
{
    uint32_t prev_tss;
    uint32_t esp0;
    uint32_t ss0;
    uint32_t esp1;
    uint32_t ss1;
    uint32_t esp2;
    uint32_t ss2;
    uint32_t cr3;
    uint32_t eip;
    uint32_t eflags;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs;
    uint32_t ldt;
    uint16_t trap, iomap_base;
} __attribute__((packed));
typedef struct tss_entry_struct tss_entry_t;

struct gdt_entry_struct
{
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_middle;
    uint8_t access;
    uint8_t granularity;
    uint8_t base_high;
} __attribute__((packed));
typedef struct gdt_entry_struct gdt_entry_t;

struct gdt_ptr_struct
{
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));
typedef struct gdt_ptr_struct gdt_ptr_t;

struct idt_entry_struct
{
    uint16_t base_lo;
    uint16_t sel;
    uint8_t always0;
    uint8_t flags;
    uint16_t base_hi;
} __attribute__((packed));
typedef struct idt_entry_struct idt_entry_t;

struct idt_ptr_struct
{
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));
typedef struct idt_ptr_struct idt_ptr_t;

typedef struct registers
{
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags, useresp, ss;
} registers_t;

/* Inline Assembly Port Operations */
static inline void outb(uint16_t port, uint8_t val)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t ret;
    __asm__ __volatile__("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t ret;
    __asm__ __volatile__("inw %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outw(uint16_t port, uint16_t val)
{
    __asm__ __volatile__("outw %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint32_t inl(uint16_t port)
{
    uint32_t ret;
    __asm__ __volatile__("inl %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outl(uint16_t port, uint32_t val)
{
    __asm__ __volatile__("outl %0, %1" : : "a"(val), "Nd"(port));
}

static inline void io_wait(void)
{
    outb(0x80, 0);
}

/* Assembly Routine Prototypes (boot.asm) */
extern void gdt_flush(uint32_t);
extern void idt_flush(uint32_t);
extern void tss_flush(void);
extern void enter_user_mode(uint32_t entry, uint32_t user_stack);
extern void load_page_directory(uint32_t *);
extern void enable_paging(void);
extern void switch_task_context(uint32_t *current_esp, uint32_t *next_esp);
extern uint32_t read_cr2(void);

extern uint32_t boot_page_directory[1024];
extern uint32_t boot_page_table1[1024];

extern void isr0(void);
extern void isr13(void);
extern void isr14(void);
extern void isr32(void);
extern void isr33(void);
extern void isr44(void);
extern void isr128(void);

/* Kernel Core Function Prototypes */
void init_gdt(void);
void init_tss(void);
void init_idt(void);
void init_pit(uint32_t frequency);
void init_mouse(void);
void init_heap(void);
void init_scheduler(void);
void init_serial(void);

void init_paging(multiboot_info_t *mbi);
void init_pmm(multiboot_info_t *mbi);
uint32_t pmm_alloc_frame(void);
void pmm_free_frame(uint32_t frame_phys);
uint32_t pmm_frames_free(void);
uint32_t pmm_frames_total(void);
void paging_map_page(uint32_t virt, uint32_t phys, uint32_t flags);

void init_ahci_driver(void);
void init_vbe_graphics(void);
void init_e1000_net(void);
void init_acpi(void);

/* ATA PIO disk driver + disk-backed MicroFS persistence */
void init_ata_driver(void);
int ata_read_sector(uint32_t lba, void *buffer);
int ata_write_sector(uint32_t lba, const void *buffer);
void fs_load_from_disk(void);
void fs_save_to_disk(void);

void elf_load_executable(const char *filename);
void kernel_panic(const char *reason, registers_t *regs);
void spinlock_lock(spinlock_t *lock);
void spinlock_unlock(spinlock_t *lock);

void play_sound(uint32_t nFrequence);
void nosound(void);
void beep(void);
void serial_write(char c);
void serial_print(const char *str);

void *kmalloc(size_t size);
void kfree(void *ptr);
size_t heap_get_used(void);

void orbit_clear_screen(vga_color_t bg);
void orbit_print(const char *data, vga_color_t fg, vga_color_t bg);
void orbit_put_char(char c, vga_color_t fg, vga_color_t bg);
void launch_gui_mode(void);

void get_rtc_time(uint8_t *hour, uint8_t *min, uint8_t *sec);
void get_rtc_date(uint8_t *day, uint8_t *month, uint32_t *year);

void pci_scan(void);
void execute_orbit_binary(const char *filename);

void isr_handler(registers_t *regs);
void kernel_main(uint32_t magic, multiboot_info_t *mbi);

#endif // ORBITOS_H
