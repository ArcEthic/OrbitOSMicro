# OrbitOSMicro

**A bare-metal 32-bit x86 operating system kernel built from first principles.**

OrbitOSMicro is an independent systems engineering project developed under [ArcEthic](https://github.com). It boots via a Multiboot1-compliant higher-half trampoline (`0xC0000000`) and implements core OS primitives—including virtual memory paging, preemptive multitasking, disk-backed storage, and a linear-framebuffer GUI compositor—without external libraries or runtime dependencies.

---

## Architecture & Core Features

### Boot & Memory Management
* **Higher-Half Kernel (`boot.asm`, `linker.ld`):** Multiboot1 entry point that initializes early page tables, enables paging (`CR0`), unmaps the low identity region, and jumps to virtual base `0xC0000000`.
* **Physical Memory Manager (PMM):** Bitmap-based 4 KB frame allocator tracking available RAM reported by the bootloader while protecting kernel and BIOS regions.
* **Dynamic Virtual Paging:** On-demand 4 KB page mapping (`paging_map_page`) with support for user/supervisor privilege separation and TLB invalidation (`invlpg`).
* **Kernel Heap:** Spinlock-synchronized `kmalloc` / `kfree` allocator with adjacent free-block coalescing over a 1 MB dynamic heap.

### Multitasking & Privilege Levels
* **Preemptive Kernel Scheduler:** Round-robin task switching driven by a 100 Hz Programmable Interval Timer (PIT) IRQ0 interrupt (`switch_task_context`).
* **CPU Descriptor Tables & Syscalls:** Full GDT, TSS, and 256-entry IDT setup with PIC remapping, exception handling (`#DE`, `#GP`, `#PF`) with stack-trace panic dumps, Ring-3 user mode entry via `iretd`, and an `int 0x80` syscall gate.

### Storage & Executable Loaders
* **ATA PIO Disk Driver:** 28-bit LBA primary master sector read/write (`ata_read_sector`, `ata_write_sector`) with cache flushing.
* **Persistent MicroFS:** Lightweight file system stored across LBA sectors (`ORBT` magic header) that persists created, modified, and deleted files across reboots.
* **ELF32 & `.orbit` Loaders:** Maps `PT_LOAD` segments of standard 32-bit ELF binaries to their linked virtual addresses and executes custom flat `.orbit` binaries.

### Graphics, I/O & Interactive Shell
* **Bochs/QEMU VBE Graphics & Compositor:** Dynamically detects PCI display hardware, maps the 32-bpp linear framebuffer (`1024x768`) to `0xE0000000`, and renders alpha-blended windows with custom 8×8 glyph rendering and an RGBA mouse cursor.
* **Hardware Drivers:** COM1 serial debugging (`0x3F8`), PS/2 keyboard & mouse (IRQ1 / IRQ12), CMOS Real-Time Clock (RTC), PCI bus enumerator, and PC speaker tone generator.
* **Built-in Shell:** Interactive VGA text-mode terminal with command history, tab autocompletion, and diagnostic utilities.

---

## Repository Structure

```text
├── boot.asm       # Multiboot1 header, higher-half page tables, GDT/IDT/TSS flush, context switch & ISR stubs
├── kernel.c       # PMM, paging, heap, scheduler, ATA/MicroFS, ELF/Orbit loaders, GUI compositor & shell
├── orbitos.h      # Kernel data structures, hardware port I/O inline assembly & subsystem prototypes
└── linker.ld      # Higher-half linker script (1 MB physical load address -> 0xC0000000 virtual base)
```

---

## Building & Running (QEMU)

### Prerequisites
* `nasm` (Netwide Assembler)
* `i686-elf-gcc` & `i686-elf-ld` (or `gcc -m32` / `ld -m elf_i386` with `-ffreestanding -fno-stack-protector -nostdlib`)
* `qemu-system-i386`

### Compile & Link
```bash
# Assemble the higher-half boot trampoline and ISR stubs
nasm -f elf32 boot.asm -o boot.o

# Compile the freestanding C kernel
i686-elf-gcc -std=gnu99 -ffreestanding -O2 -Wall -Wextra -c kernel.c -o kernel.o

# Link using the higher-half linker script
i686-elf-ld -T linker.ld -nostdlib boot.o kernel.o -o orbitosmicro.bin
```

### Boot in QEMU
To test disk persistence (`MicroFS`) and VBE graphics mode (`gui`), attach a raw disk image and use standard VGA:

```bash
# Create a blank 16 MB disk image for MicroFS persistence
qemu-img create -f raw disk.img 16M

# Launch OrbitOSMicro with serial logging to terminal
qemu-system-i386 \
  -kernel orbitosmicro.bin \
  -drive file=disk.img,format=raw,index=0,media=disk \
  -vga std \
  -serial stdio
```

---

## Shell Commands

| Command | Description |
| :--- | :--- |
| `help` | Display all available kernel shell commands |
| `mem` / `meminfo` | Show kernel heap usage and PMM 4 KB frame statistics |
| `ls`, `cat`, `write`, `rm` | Manage files in the disk-backed MicroFS |
| `sync` | Force-flush MicroFS metadata and data sectors to ATA disk |
| `ps` | List active scheduler tasks, states, and PIT tick counts |
| `pci` | Enumerate devices across the PCI bus |
| `gui` / `gfxinfo` | Switch to `1024x768x32` VBE mode and render alpha-blended windows |
| `elf <file>` | Map and execute an ELF32 binary from MicroFS |
| `orbit <file>` | Load and run a flat `.orbit` executable (e.g., `orbit app.orbit`) |
| `user` | Demonstrate dropping privilege level to Ring 3 via `iretd` |
| `date` / `time` / `uptime` | Query CMOS RTC date/time or 100 Hz PIT uptime |
| `reboot` | Trigger a clean CPU reset via triple fault |

---

## Current Scope & Roadmap

* **Networking & AHCI:** PCI enumeration currently detects network controllers (class `0x02`) and storage devices; full E1000 TX/RX descriptor rings, TCP/IP stack, and AHCI DMA command lists are planned for future iterations.
* **Process Isolation:** ELF binaries currently execute in Ring 0 within the kernel address space; per-process page directories and `fork`/`exec` isolation are on the roadmap.

---

<p align="center">
  Built by <strong><a href="https://github.com">ArcEthic</a></strong>
</p>
