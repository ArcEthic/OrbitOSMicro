# OrbitOSMicro

**A bare-metal 32-bit x86 operating system kernel built from first principles.**

OrbitOSMicro is an independent systems engineering project developed under [ArcEthic](https://github.com/ArcEthic). It boots via a Multiboot1-compliant higher-half trampoline (`0xC0000000`) and implements core OS primitives—including virtual memory paging, preemptive multitasking, disk-backed storage, and a linear-framebuffer GUI compositor—without external libraries or runtime dependencies.

---


<p align="center">
  <img src="https://github.com/user-attachments/assets/f907302b-6e86-4f52-a965-6aad74a9b2e0" alt="OrbitOSMicro Boot Banner & Interactive Shell" width="75%" />
  <br />
  <sub><em>Higher-half kernel boot banner and interactive VGA shell prompt</em></sub>
</p>

| Built-in Shell Command Reference | PMM Memory, PCI Bus & VBE Display Info |
| :---: | :---: |
| <img src="https://github.com/user-attachments/assets/3c9450f4-33b3-4409-ac7b-33217151b9ee" alt="Built-in Shell Command Reference" width="100%" /> | <img src="https://github.com/user-attachments/assets/a3df6083-e768-47b8-a4a4-f2d4567289bd" alt="PMM Memory, PCI Bus and VBE Display Info" width="100%" /> |

| Preemptive Scheduler, MicroFS & RTC Clock | Hardware & Memory Diagnostics |
| :---: | :---: |
| <img src="https://github.com/user-attachments/assets/d1bcd29b-e5ef-4202-92dc-4bae150759a0" alt="Preemptive Scheduler, MicroFS and RTC Clock" width="100%" /> | <img src="https://github.com/user-attachments/assets/7786df95-5e55-4d11-8bc7-766f8e32eea8" alt="Memory Info and PCI Bus Enumeration" width="100%" /> |

<p align="center">
  <img src="https://github.com/user-attachments/assets/abee1608-5959-400b-9923-1b918e1a4407" alt="1024x768x32 VBE Linear-Framebuffer GUI Compositor" width="80%" />
  <br />
  <sub><em>1024×768×32 VBE linear-framebuffer compositor with alpha-blended windows and RGBA cursor</em></sub>
</p>



## Repository Structure

```text
├── boot/
│   └── boot.asm              # Multiboot1 header, higher-half page tables, GDT/IDT/TSS flush & ISR stubs
├── src/
│   └── kernel.c              # PMM, paging, heap, scheduler, ATA/MicroFS, ELF/Orbit loaders, GUI & shell
├── include/
│   └── orbitos.h             # Kernel data structures, hardware port I/O & subsystem prototypes
├── linker/
│   └── linker.ld             # Higher-half linker script (1 MB physical -> 0xC0000000 virtual base)
├── iso/
│   └── boot/grub/grub.cfg    # GRUB Multiboot boot menu configuration
├── originals/                # Uncompiled archival snapshot of the initial 4-file monolithic prototype
├── Makefile                  # Build, bootable ISO, and QEMU launch targets
└── .gitignore                # Excludes build/, *.o, *.bin, *.elf, *.iso, and disk images
```

---

## Architecture & Core Features

### Boot & Memory Management
* **Higher-Half Kernel (`boot/boot.asm`, `linker/linker.ld`):** Multiboot1 entry point that initializes early page tables, enables paging (`CR0`), unmaps the low identity region, and jumps to virtual base `0xC0000000`.
* **Physical Memory Manager (PMM):** Bitmap-based 4 KB frame allocator tracking available RAM reported by the bootloader while protecting kernel and BIOS regions.
* **Dynamic Virtual Paging:** On-demand 4 KB page mapping (`paging_map_page`) with user/supervisor privilege separation and TLB invalidation (`invlpg`).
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

## Building & Running

### Prerequisites
* `nasm` (Netwide Assembler)
* `make`
* Cross-compiler toolchain: `i686-elf-gcc` & `i686-elf-ld`
* ISO & Emulation tools: `grub-mkrescue`, `xorriso`, and `qemu-system-i386`

### Build & Launch

```bash
# Clone the repository
git clone https://github.com/ArcEthic/OrbitOSMicro.git
cd OrbitOSMicro

# Build kernel binary (build/orbitosmicro.bin) and bootable ISO (build/orbitosmicro.iso)
make

# Launch OrbitOSMicro in QEMU (with persistent 16 MB MicroFS disk & serial stdio)
make run

# Boot kernel directly in QEMU without building an ISO
make run-kernel

# Remove build artifacts
make clean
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

* **Modular Kernel Refactor:** Decompose `src/kernel.c` into dedicated subsystems (`mm/`, `cpu/`, `drivers/`, `fs/`) as new hardware drivers are added.
* **Networking & AHCI:** PCI enumeration currently detects network controllers (class `0x02`) and storage devices; full E1000 TX/RX descriptor rings, TCP/IP stack, and AHCI DMA command lists are planned for future iterations.
* **Process Isolation:** ELF binaries currently execute in Ring 0 within the kernel address space; per-process page directories and `fork`/`exec` isolation are on the roadmap.

## Source Archive (`originals/`)

The `originals/` directory preserves the initial flat 4-file prototype (`boot.asm`, `kernel.c`, `orbitos.h`, `linker.ld`) prior to modularizing the project layout and build system. It is excluded from `Makefile` targets and retained strictly as a historical reference.

---

<p align="center">
  Built by <strong><a href="https://github.com/ArcEthic">ArcEthic</a></strong>
</p>

