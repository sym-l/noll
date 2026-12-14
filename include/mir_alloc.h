/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef MIR_ALLOC_H
#define MIR_ALLOC_H
#include <stddef.h>
#include "mir.h"
#include "mir_interference.h"
#include "mir_liveness.h"
/*
 * Deterministic linear-scan register allocation over MIR liveness.
 * The caller supplies an abstract pool of physical registers, each
 * tagged with the value kind (register class) it can hold; no target
 * names or ABI rules are involved. Allocation is metadata only: MIR
 * instructions are never rewritten. The caller owns the result and
 * releases it with mir_allocation_free.
 */
typedef enum {
    MIR_ALLOC_OK,
    MIR_ALLOC_INVALID_MODULE,
    MIR_ALLOC_INVALID_POOL,
    MIR_ALLOC_INVALID_MIR,
    MIR_ALLOC_INVALID_ALLOCATION,
    MIR_ALLOC_OUT_OF_MEMORY
} MirAllocStatus;
typedef struct {
    int id;
    MirValueKind kind;
    /* Optional target hint (zero from older initializers): the
     * register is callee-saved, so values live across a call are
     * preferentially assigned to it, avoiding per-call
     * preservation pushes. */
    int callee_saved;
} MirPhysicalRegister;
typedef struct {
    const MirPhysicalRegister *registers;
    size_t register_count;
} MirRegisterPool;
typedef enum {
    MIR_LOCATION_REGISTER,
    MIR_LOCATION_SPILL
} MirLocationKind;
typedef struct {
    int vreg;
    MirValueKind kind;
    MirLocationKind location;
    int physical_register;
    int spill_slot;
} MirVRegAssignment;
typedef struct {
    int function_id;
    MirVRegAssignment *assignments;
    size_t assignment_count;
    size_t spilled_register_count;
    size_t spill_slot_count;
} MirFunctionAllocation;
typedef struct {
    MirFunctionAllocation *functions;
    size_t function_count;
} MirAllocation;
MirAllocStatus mir_allocate(const MirModule *module, const MirRegisterPool *pool, MirAllocation **out_allocation);
/* Same allocation using caller-computed analyses (not freed here). */
MirAllocStatus mir_allocate_with_analyses(const MirModule *module, const MirRegisterPool *pool, const MirLiveness *live, const MirInterference *graph, MirAllocation **out_allocation);
MirAllocStatus mir_allocation_validate(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation);
/* Same validation reusing caller-built liveness/interference
 * analyses (ownership stays with the caller). */
MirAllocStatus mir_allocation_validate_precomputed(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, const MirLiveness *live, const MirInterference *graph);
void mir_allocation_free(MirAllocation *allocation);
const char *mir_alloc_status_string(MirAllocStatus status);
#endif
