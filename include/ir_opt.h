/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef IR_OPT_H
#define IR_OPT_H
#include "ir.h"
typedef enum {
    IR_OPT_OK,
    IR_OPT_INVALID_MODULE,
    IR_OPT_INVALID_IR,
    IR_OPT_OUT_OF_MEMORY
} IrOptStatus;
typedef struct {
    int constant_folding;
    int constant_propagation;
    int copy_propagation;
    int dead_code;
    int unreachable_code;
    int algebraic;
    int tail_call;
} IrOptOptions;
IrOptOptions ir_opt_default_options(void);
IrOptStatus ir_optimize_module(const IrModule *input, const IrOptOptions *options, IrModule **result);
/* Inlines small, non-recursive, capture-free top-level
 * functions at their direct call sites, in place. Called by
 * the driver between IR lowering and optimization so the
 * optimizer can fold the inlined bodies. */
IrOptStatus ir_inline_small(IrModule *module);
IrOptStatus ir_inline_small_with_limit(IrModule *module, size_t max_instructions);
/* Hoists loop-invariant IR constants to loop preheaders. */
IrOptStatus ir_hoist_constants(IrModule *module);
IrOptStatus ir_optimize_function(const IrFunction *input, const IrOptOptions *options, IrFunction **result);
const char *ir_opt_status_string(IrOptStatus status);
#endif
