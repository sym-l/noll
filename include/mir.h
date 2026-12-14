/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef MIR_H
#define MIR_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "ast.h"
/*
 * Machine-independent IR (MIR): explicit basic blocks, virtual registers,
 * local stack slots, and typed arithmetic. See docs/mir.md.
 * Value kinds are carried per virtual register at definition sites.
 * Boolean values are a distinct kind: they occupy a general-purpose
 * register or word slot holding the normalized values 0 and 1, and
 * are allocated from the integer register pool. Conversions between
 * bool and int are explicit BTOI/ITOB instructions; bool and float
 * conversions go through ITOF (bool source) and ITOB (float source,
 * normalized by a nonzero test).
 */
typedef enum {
    MIR_VALUE_INT,
    MIR_VALUE_FLOAT,
    MIR_VALUE_BOOL
} MirValueKind;
typedef enum {
    MIR_CONST_INT,
    MIR_CONST_FLOAT,
    MIR_MOV,
    MIR_LOAD,
    MIR_STORE,
    MIR_NEG,
    MIR_NOT,
    MIR_ADD,
    MIR_SUB,
    MIR_MUL,
    MIR_DIV,
    MIR_MOD,
    MIR_POW,
    MIR_CMP,
    MIR_AND,
    MIR_OR,
    MIR_FTOI,
    MIR_ITOF,
    MIR_BTOI,
    MIR_ITOB,
    MIR_TRUNC32,
    MIR_TRUNC,
    MIR_ADDR,
    MIR_LOAD_MEM,
    MIR_STORE_MEM,
    MIR_CALL,
    MIR_JUMP,
    MIR_BRANCH,
    MIR_RETURN,
    /* FUNC_ADDR: destination (int) is a function pointer word;
     * function_id >= 0 internal, -2 extern by name; int_value is
     * the interpreter encoding (id + 1, negative for extern). */
    MIR_FUNC_ADDR,
    /* INDIRECT_CALL: like MIR_CALL, plus source1 (function
     * pointer vreg); function_id is -3 (internal) or -4 (extern). */
    MIR_INDIRECT_CALL,
    /* STR_ADDR: destination (int) is the address of string table
     * entry int_value; LOAD_MEM/STORE_MEM with int_value == 1 are
     * byte operations (char), otherwise word operations. */
    MIR_STR_ADDR,
    /* PHI: destination (int) is the phi result; arguments[i] is
     * the incoming value from predecessor_ids[i] of the block.
     * Phis appear only at the top of a block, in the SSA form
     * built by mir_ssa_build(). */
    MIR_PHI
} MirOp;
typedef struct {
    MirOp op;
    size_t line;
    size_t column;
    int destination;
    int source1;
    int source2;
    int64_t int_value;
    /* Set by mir_analyze_nonneg when this definition's value is
     * proved >= 0 (interval analysis, wrapping-aware). */
    int known_nonneg;
    double float_value;
    int slot_id;
    int label_id;
    int function_id;
    char *name;
    BinaryOp binary_op;
    MirValueKind kind;
    int *arguments;
    size_t argument_count;
    size_t *argument_sizes;
    int *argument_classes;
    size_t return_size;
    int return_classes[2];
    int return_memory;
} MirInstruction;
typedef struct {
    int id;
    size_t start_index;
    size_t end_index;
    MirInstruction *instructions;
    size_t instruction_count;
    int *successor_ids;
    size_t successor_count;
    int *predecessor_ids;
    size_t predecessor_count;
    int immediate_dominator;
    int has_return;
    int reachable;
} MirBasicBlock;
typedef struct {
    int slot_id;
    int variable_id;
    char *name;
    MirValueKind kind;
    size_t array_length;
} MirLocalSlot;
typedef struct {
    int slot_id;
    int function_id;
    int variable_id;
} MirCapture;
typedef struct {
    char *name;
    int vreg;
    int variable_id;
    MirValueKind kind;
    size_t size_bytes;
    int is_aggregate;
} MirParameter;
typedef struct {
    int id;
    int lexical_parent_id;
    char *name;
    MirParameter *parameters;
    size_t parameter_count;
    MirCapture *captures;
    size_t capture_count;
    MirLocalSlot *slots;
    size_t slot_count;
    MirBasicBlock *blocks;
    size_t block_count;
    MirValueKind return_kind;
    size_t return_size;
    int return_is_aggregate;
} MirFunction;
typedef struct {
    MirFunction *functions;
    size_t function_count;
    char **strings;
    size_t *string_lengths;
    size_t string_count;
} MirModule;
void mir_module_free(MirModule *module);
void mir_print(FILE *stream, const MirModule *module);
#endif
