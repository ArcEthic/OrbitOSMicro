# OrbitOSMicro Build System

# Toolchain (override on command line if needed, e.g., make CC=gcc LD=ld)
AS          := nasm
CC          := i686-elf-gcc
LD          := i686-elf-ld
QEMU        := qemu-system-i386
QEMU_IMG    := qemu-img
GRUB_MKRESCUE := grub-mkrescue

# Directories & Files
BUILD_DIR   := build
ISO_DIR     := $(BUILD_DIR)/iso
BOOT_DIR    := boot
SRC_DIR     := src
INC_DIR     := include
LINKER_SCRIPT := linker/linker.ld
GRUB_CFG    := iso/boot/grub/grub.cfg

ASM_SRC     := $(BOOT_DIR)/boot.asm
C_SRC       := $(SRC_DIR)/kernel.c

BOOT_OBJ    := $(BUILD_DIR)/boot.o
KERNEL_OBJ  := $(BUILD_DIR)/kernel.o
KERNEL_BIN  := $(BUILD_DIR)/orbitosmicro.bin
ISO_IMAGE   := $(BUILD_DIR)/orbitosmicro.iso
DISK_IMAGE  := $(BUILD_DIR)/disk.img

# Compiler, Assembler, and Linker Flags
ASFLAGS     := -f elf32
CFLAGS      := -std=gnu11 -ffreestanding -O2 -Wall -Wextra \
               -fno-stack-protector -fno-builtin -fno-pic -m32 -I$(INC_DIR)
LDFLAGS     := -T $(LINKER_SCRIPT) -nostdlib -m elf_i386

.PHONY: all iso run run-kernel clean

all: iso

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Assemble higher-half trampoline and ISR/IRQ stubs
$(BOOT_OBJ): $(ASM_SRC) | $(BUILD_DIR)
	$(AS) $(ASFLAGS) $< -o $@

# Compile freestanding C kernel
$(KERNEL_OBJ): $(C_SRC) $(INC_DIR)/orbitos.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

# Link kernel binary
$(KERNEL_BIN): $(BOOT_OBJ) $(KERNEL_OBJ) $(LINKER_SCRIPT)
	$(LD) $(LDFLAGS) $(BOOT_OBJ) $(KERNEL_OBJ) -o $@

# Build bootable GRUB ISO
iso: $(ISO_IMAGE)

$(ISO_IMAGE): $(KERNEL_BIN) $(GRUB_CFG)
	mkdir -p $(ISO_DIR)/boot/grub
	cp $(KERNEL_BIN) $(ISO_DIR)/boot/orbitos.bin
	cp $(GRUB_CFG) $(ISO_DIR)/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -o $@ $(ISO_DIR)

# Create persistent 16 MB raw disk image for MicroFS
$(DISK_IMAGE): | $(BUILD_DIR)
	$(QEMU_IMG) create -f raw $@ 16M

# Boot ISO in QEMU with persistent ATA disk, VBE graphics, and serial console
run: $(ISO_IMAGE) $(DISK_IMAGE)
	$(QEMU) -cdrom $(ISO_IMAGE) \
		-drive file=$(DISK_IMAGE),format=raw,index=0,media=disk \
		-vga std \
		-serial stdio

# Direct Multiboot kernel boot (skips GRUB ISO creation)
run-kernel: $(KERNEL_BIN) $(DISK_IMAGE)
	$(QEMU) -kernel $(KERNEL_BIN) \
		-drive file=$(DISK_IMAGE),format=raw,index=0,media=disk \
		-vga std \
		-serial stdio

# Remove all build artifacts and disk image
clean:
	rm -rf $(BUILD_DIR)

