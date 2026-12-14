/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef MIR_REWRITE_H
#define MIR_REWRITE_H
#include <stddef.h>
#include <stdint.h>
#include "mir.h"
#include "mir_alloc.h"
/*
 * Allocated MIR: the result of applying a register allocation to MIR.
 * Operands name physical registers from the caller's pool, spill
 * slots, or immediates explicitly. Spilled values are materialized
 * into temporary physical registers by RELOAD instructions before
 * each use and written back by SPILL_STORE instructions after each
 * definition. The original MIR module is never modified. The caller
 * owns the result and releases it with mir_allocated_free.
 */
typedef enum {
    MIR_OPERAND_REGISTER,
    MIR_OPERAND_SPILL,
    MIR_OPERAND_IMMEDIATE_INT,
    MIR_OPERAND_IMMEDIATE_FLOAT
} MirOperandKind;
typedef struct {
    MirOperandKind kind;
    int physical_register;
    int spill_slot;
    int64_t int_value;
    double float_value;
    int virtual_register;
    MirValueKind value_kind;
} MirAllocatedOperand;
typedef enum {
    MIR_ALLOC_CONST_INT,
    MIR_ALLOC_CONST_FLOAT,
    MIR_ALLOC_MOV,
    MIR_ALLOC_LOAD,
    MIR_ALLOC_STORE,
    MIR_ALLOC_NEG,
    MIR_ALLOC_NOT,
    MIR_ALLOC_ADD,
    MIR_ALLOC_SUB,
    MIR_ALLOC_MUL,
    MIR_ALLOC_DIV,
    MIR_ALLOC_MOD,
    MIR_ALLOC_POW,
    MIR_ALLOC_CMP,
    MIR_ALLOC_AND,
    MIR_ALLOC_OR,
    MIR_ALLOC_FTOI,
    MIR_ALLOC_ITOF,
    MIR_ALLOC_BTOI,
    MIR_ALLOC_ITOB,
    MIR_ALLOC_TRUNC32,
    MIR_ALLOC_TRUNC,
    MIR_ALLOC_ADDR,
    MIR_ALLOC_LOAD_MEM,
    MIR_ALLOC_STORE_MEM,
    MIR_ALLOC_CALL,
    MIR_ALLOC_JUMP,
    MIR_ALLOC_BRANCH,
    MIR_ALLOC_RETURN,
    MIR_ALLOC_FUNC_ADDR,
    MIR_ALLOC_INDIRECT_CALL,
    MIR_ALLOC_STR_ADDR,
    MIR_ALLOC_RELOAD,
    MIR_ALLOC_SPILL_STORE
} MirAllocOp;
typedef struct {
    MirAllocOp op;
    size_t line;
    size_t column;
    MirAllocatedOperand destination;
    MirAllocatedOperand source1;
    MirAllocatedOperand source2;
    int64_t int_value;
    int known_nonneg;
    double float_value;
    int slot_id;
    int label_id;
    int function_id;
    char *name;
    BinaryOp binary_op;
    MirValueKind kind;
    MirAllocatedOperand *arguments;
    size_t argument_count;
    size_t *argument_sizes;
    int *argument_classes;
    size_t return_size;
    int return_classes[2];
    int return_memory;
} MirAllocatedInstruction;
typedef struct {
    int id;
    size_t start_index;
    size_t end_index;
    MirAllocatedInstruction *instructions;
    size_t instruction_count;
    int *successor_ids;
    size_t successor_count;
    int *predecessor_ids;
    size_t predecessor_count;
    int immediate_dominator;
    int has_return;
    int reachable;
} MirAllocatedBlock;
typedef struct {
    char *name;
    int vreg;
    int variable_id;
    MirValueKind kind;
    MirAllocatedOperand location;
    size_t size_bytes;
    int is_aggregate;
} MirAllocatedParameter;
typedef struct {
    int id;
    int lexical_parent_id;
    char *name;
    MirAllocatedParameter *parameters;
    size_t parameter_count;
    MirCapture *captures;
    size_t capture_count;
    MirLocalSlot *slots;
    size_t slot_count;
    MirAllocatedBlock *blocks;
    size_t block_count;
    MirValueKind return_kind;
    size_t return_size;
    int return_is_aggregate;
} MirAllocatedFunction;
typedef struct {
    MirAllocatedFunction *functions;
    size_t function_count;
    char **strings;
    size_t *string_lengths;
    size_t string_count;
} MirAllocatedModule;
typedef enum {
    MIR_REWRITE_OK,
    MIR_REWRITE_INVALID_MODULE,
    MIR_REWRITE_INVALID_POOL,
    MIR_REWRITE_INVALID_MIR,
    MIR_REWRITE_INVALID_ALLOCATION,
    MIR_REWRITE_NO_TEMP_REGISTER,
    MIR_REWRITE_OUT_OF_MEMORY
} MirRewriteStatus;
MirRewriteStatus mir_promote_locals(MirModule *module);
void mir_promote_fields(MirModule *module);
MirRewriteStatus mir_rewrite_allocate(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, MirAllocatedModule **out_module);
/* Same rewrite using caller-computed analyses (not freed here). */
MirRewriteStatus mir_rewrite_allocate_with_analyses(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, const MirLiveness *live, const MirInterference *graph, MirAllocatedModule **out_module);
MirRewriteStatus mir_allocated_validate(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, const MirAllocatedModule *allocated);
void mir_allocated_free(MirAllocatedModule *module);
const char *mir_rewrite_status_string(MirRewriteStatus status);
#endif
