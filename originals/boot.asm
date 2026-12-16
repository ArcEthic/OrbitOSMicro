; OrbitOS boot.asm
; Multiboot1-compliant higher-half x86 boot trampoline + low-level
; CPU primitives (GDT/IDT/TSS loads, paging control, context switch,
; ring-3 entry, ISR stubs).
;
; Everything in the .boot* sections is linked AND loaded at a low
; physical address (see linker.ld) because it must run before paging
; is enabled. Everything else is linked high (0xC0000000+) and only
; loaded low; it only becomes reachable once paging is turned on and
; we jump into the higher-half mapping.

KERNEL_VIRTUAL_BASE equ 0xC0000000
KERNEL_PAGE_NUMBER  equ (KERNEL_VIRTUAL_BASE >> 22)

; ---------------------------------------------------------------
; Multiboot1 header (must be within the first 8KB of the file)
; ---------------------------------------------------------------
section .multiboot
align 4
    MB_MAGIC    equ 0x1BADB002
    MB_ALIGN    equ 1 << 0        ; align loaded modules on page boundaries
    MB_MEMINFO  equ 1 << 1        ; provide memory map
    MB_FLAGS    equ MB_ALIGN | MB_MEMINFO
    dd MB_MAGIC
    dd MB_FLAGS
    dd -(MB_MAGIC + MB_FLAGS)

; ---------------------------------------------------------------
; Boot-time page directory / page table (identity + higher-half map
; of the first 4MB physical). Linked at low physical addresses, so
; these labels ARE physical addresses (no paging active yet).
; ---------------------------------------------------------------
section .boot.data
align 4096
global boot_page_directory
boot_page_directory:
    dd (boot_page_table1 + 0x003)                 ; PDE 0: identity map 0-4MB
    times (KERNEL_PAGE_NUMBER - 1) dd 0
    dd (boot_page_table1 + 0x003)                  ; PDE 768: 0xC0000000 -> 0-4MB
    times (1024 - KERNEL_PAGE_NUMBER - 1) dd 0

align 4096
global boot_page_table1
boot_page_table1:
    %assign i 0
    %rep 1024
        dd (i * 4096) | 0x003          ; present, read/write, supervisor
        %assign i i+1
    %endrep

section .boot.bss
align 16
global stack_bottom
global stack_top
stack_bottom:
    resb 16384                          ; 16KB kernel bootstrap stack
stack_top:

; ---------------------------------------------------------------
; Entry point (must run at its LOW physical load address)
; ---------------------------------------------------------------
section .boot.text
global _start
extern kernel_main

_start:
    ; Save multiboot info (ebx = info ptr, eax = magic) for later use
    mov edi, ebx
    mov esi, eax

    ; Point CR3 at our boot page directory (physical address == label,
    ; since this section has no virtual-base offset)
    mov eax, boot_page_directory
    mov cr3, eax

    ; Enable paging (CR0 bit 31) + write-protect (bit 16)
    mov eax, cr0
    or eax, 0x80010000
    mov cr0, eax

    ; Jump to the higher-half linked address of .higher_half
    lea eax, [.higher_half]
    jmp eax

section .text
.higher_half:
    ; Now executing from the 0xC0000000+ mapping. Unmap the low
    ; identity entry to enforce higher-half isolation.
    mov dword [boot_page_directory], 0
    invlpg [0]

    ; stack_top is a LOW physical-linked symbol (it lives in .boot.bss).
    ; The low identity mapping was just removed above, so we must use
    ; its higher-half virtual alias (still valid via the PDE 768
    ; mapping) rather than the raw low address, or the very first
    ; push here page-faults into nothing.
    mov esp, stack_top + KERNEL_VIRTUAL_BASE
    push edi                            ; multiboot info ptr (unused for now)
    push esi                            ; multiboot magic
    call kernel_main

.hang:
    cli
    hlt
    jmp .hang

; ---------------------------------------------------------------
; CPU control primitives
; ---------------------------------------------------------------
global gdt_flush
gdt_flush:
    mov eax, [esp + 4]
    lgdt [eax]
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    jmp 0x08:.flush
.flush:
    ret

global tss_flush
tss_flush:
    mov ax, 0x2B                        ; GDT selector 5, RPL 3
    ltr ax
    ret

global idt_flush
idt_flush:
    mov eax, [esp + 4]
    lidt [eax]
    ret

global load_page_directory
load_page_directory:
    mov eax, [esp + 4]
    mov cr3, eax
    ret

global enable_paging
enable_paging:
    mov eax, cr0
    or eax, 0x80000000
    mov cr0, eax
    ret

global read_cr2
read_cr2:
    mov eax, cr2
    ret

; void switch_task_context(uint32_t *save_esp_to, uint32_t *load_esp_from)
global switch_task_context
switch_task_context:
    mov eax, [esp + 4]                  ; &current->esp
    mov edx, [esp + 8]                  ; &next->esp
    push ebp
    push ebx
    push esi
    push edi
    mov [eax], esp                      ; save current stack pointer
    mov esp, [edx]                      ; switch to next task's stack pointer
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

; void enter_user_mode(uint32_t entry, uint32_t user_stack)
global enter_user_mode
enter_user_mode:
    mov eax, [esp + 4]                  ; entry point
    mov ecx, [esp + 8]                  ; user stack (0 = use default)
    mov ax, 0x23                        ; user data selector (0x20 | RPL3)
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov eax, [esp + 4]                  ; ax clobbered above, reload entry

    push dword 0x23                     ; user SS
    cmp ecx, 0
    jne .custom_stack
    mov ecx, stack_top + KERNEL_VIRTUAL_BASE ; see note in _start: must use the high alias
.custom_stack:
    push ecx                            ; user ESP
    pushfd
    pop ebx
    or ebx, 0x200                       ; enable interrupts (IF)
    push ebx                            ; EFLAGS
    push dword 0x1B                     ; user CS (0x18 | RPL3)
    push eax                            ; target EIP
    iretd

; ---------------------------------------------------------------
; ISR stubs
; ---------------------------------------------------------------
%macro ISR_NOERRCODE 1
global isr%1
isr%1:
    cli
    push dword 0
    push dword %1
    jmp isr_common_stub
%endmacro

%macro ISR_ERRCODE 1
global isr%1
isr%1:
    cli
    push dword %1
    jmp isr_common_stub
%endmacro

ISR_NOERRCODE 0    ; Divide by zero
ISR_ERRCODE   13   ; General Protection Fault
ISR_ERRCODE   14   ; Page Fault
ISR_NOERRCODE 32   ; PIT timer (IRQ0)
ISR_NOERRCODE 33   ; PS/2 keyboard (IRQ1)
ISR_NOERRCODE 44   ; PS/2 mouse (IRQ12)
ISR_NOERRCODE 128  ; int 0x80 syscall

extern isr_handler
global isr_common_stub
isr_common_stub:
    pusha
    push ds
    push es
    push fs
    push gs

    mov ax, 0x10                        ; kernel data selector
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax

    push esp                            ; registers_t* argument
    call isr_handler
    add esp, 4

    pop gs
    pop fs
    pop es
    pop eax
    mov ds, ax
    popa
    add esp, 8                          ; drop error code + int_no
    sti
    iretd
