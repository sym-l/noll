/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef MIR_LOWER_H
#define MIR_LOWER_H
#include "ir.h"
#include "mir.h"
/*
 * Lowering from noll IR to MIR. The source module is validated first and
 * never modified; the generated MIR module is validated before it is
 * returned. The caller owns the result and releases it with
 * mir_module_free.
 */
typedef enum {
    MIR_LOWER_OK,
    MIR_LOWER_INVALID_MODULE,
    MIR_LOWER_INVALID_IR,
    MIR_LOWER_OUT_OF_MEMORY
} MirLowerStatus;
MirLowerStatus mir_lower(const IrModule *module, MirModule **out_module);
const char *mir_lower_status_string(MirLowerStatus status);
#endif
