/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef X86_ABI_H
#define X86_ABI_H
#include <stddef.h>
#include "x86_mir.h"
/*
 * System V AMD64 ABI lowering for x86-64 Machine IR. Applied after
 * stack frame layout: parameters are classified independently per
 * register class (integer arguments consume RDI, RSI, RDX, RCX, R8,
 * R9 in order; floating arguments consume XMM0-XMM7 in order; the
 * rest go on the stack at [rbp+16], [rbp+24], ... in the callee and
 * at [rsp], [rsp+8], ... in the caller). Calls are lowered to
 * explicit argument moves, caller-saved preservation, stack argument
 * placement owned by the caller, and a return-value move through RAX
 * or XMM0. Variadic noll functions do not exist, and calls to unknown
 * or variadic symbols are rejected rather than approximated.
 */
typedef enum {
    X86_ABI_OK,
    X86_ABI_INVALID_MODULE,
    X86_ABI_INVALID_MIR,
    X86_ABI_INVALID_CALL,
    X86_ABI_UNSUPPORTED_VARIADIC,
    X86_ABI_OUT_OF_MEMORY
} X86AbiStatus;
X86AbiStatus x86_abi_apply(X86MachineModule *module);
X86AbiStatus x86_abi_validate(const X86MachineModule *module);
const char *x86_abi_status_string(X86AbiStatus status);
#endif
