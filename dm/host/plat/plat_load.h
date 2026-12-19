// 64-bit words read with plain loads from memory that may not be readable: 0 = all n (1 or more) read into out, -1 = a page that could not be (out holds the words before it).
// plat_mem_read asks the kernel instead, a system call a read: ~3,000 one-handle reads a frame cost the replay thread 2.5 ms in Ocarina's Castle Town (2026-12-11).
// The caller registers plat_load_fault as a fault hook first (dm_fault_hook_register). Not from a signal handler: the fault would come with its signal blocked.
// Included by one file of a program (the assembly's symbols)
#pragma once
#include "plat.h"
int plat_load64(uint64_t *out, const uint64_t *src, uint64_t n);
extern const char plat_load64_at[] __asm__(PLAT_ASM_SYM(plat_load64_at)), plat_load64_failed[] __asm__(PLAT_ASM_SYM(plat_load64_failed));
__asm__(".text\n.p2align 2\n"
        ".globl " PLAT_ASM_SYM(plat_load64) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(plat_load64) "\n"
        ".globl " PLAT_ASM_SYM(plat_load64_at) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(plat_load64_at) "\n"
        ".globl " PLAT_ASM_SYM(plat_load64_failed) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(plat_load64_failed) "\n"
        PLAT_ASM_SYM(plat_load64) ":\n"
        "    hint #34\n"   // bti c
        PLAT_ASM_SYM(plat_load64_at) ":\n"
        "    ldr x3, [x1], #8\n"   // the only instruction that may fault (out is the caller's own)
        "    str x3, [x0], #8\n"
        "    subs x2, x2, #1\n"
        "    b.ne " PLAT_ASM_SYM(plat_load64_at) "\n"
        "    mov w0, #0\n"
        "    ret\n"
        PLAT_ASM_SYM(plat_load64_failed) ":\n"
        "    mov w0, #-1\n"
        "    ret\n");
static inline int plat_load_fault(void *addr, int is_write, void *uc_) {
    (void)addr; (void)is_write; ucontext_t *uc = uc_;
    if ((uintptr_t)PLAT_UC_PC(uc) != (uintptr_t)plat_load64_at) return 0;
    PLAT_UC_PC(uc) = (uintptr_t)plat_load64_failed;
    return 1;
}
