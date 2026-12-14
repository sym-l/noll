/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef X86_ASM_H
#define X86_ASM_H
#include <stdio.h>
#include "x86_mir.h"
/*
 * Assembly-text backend: renders a validated X86MachineModule
 * (after ABI lowering) as Intel-syntax assembly for NASM or FASM.
 * The generated code is instruction-for-instruction the same
 * machine IR the ELF writer encodes; only the assembler and object
 * container differ. entry_name, when non-NULL, names the public
 * entry label for the function called "main" (mirroring the ELF
 * writer); otherwise every function gets a local fn_<id> label.
 */
typedef enum {
    X86_ASM_OK,
    X86_ASM_INVALID_MODULE,
    X86_ASM_OUT_OF_MEMORY,
    X86_ASM_IO_ERROR
} X86AsmStatus;
X86AsmStatus x86_asm_write(const X86MachineModule *module, FILE *out, int fasm_syntax, const char *entry_name);
const char *x86_asm_status_string(X86AsmStatus status);
#endif
