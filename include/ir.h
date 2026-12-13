/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef IR_H
#define IR_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "ast.h"
/*
 * Operand fields by opcode:
 *  CONST: destination, constant_value
 *  LOAD: destination, variable_id, name
 *  STORE: variable_id, source1, name
 *  DECLARE: variable_id, source1, name (creates the binding)
 *  UNARY: destination, source1, unary_op
 *  BINARY: destination, source1, source2, binary_op
 *  CALL: destination, function_id, name, arguments[]
 *        function_id >= 0: user call by id; function_id == -1: builtin by name
 *  LABEL: label                   JUMP: label
 *  BRANCH: source1, label (jump when source1 != 0)
 *  RETURN: source1
 *  MOV: destination, source1
 *  ADDR: destination (int), variable_id (address of a variable)
 *  LOAD_MEM: destination, source1 (address); kind is the pointee kind
 *  STORE_MEM: source1 (value), source2 (address); kind is pointee kind
 *  DECLARE: array_length > 0 marks an array variable of that length
 *  CAST: destination, source1 (explicit conversion; is_int is the
 *        destination kind, source_is_int/source_is_bool the source kind)
 * The is_int flag on every other instruction is the kind of the
 * value it defines (or, for STORE/DECLARE, of the variable it
 * writes). source_is_int is meaningful only for CAST.
 * Temporary and label ids are unique within one function, except the
 * per-function result slot, which is a mutable temporary rewritten by
 * value-producing statements and read by the implicit return.
 */
typedef enum {
    IR_CONST,
    IR_LOAD,
    IR_STORE,
    IR_UNARY,
    IR_BINARY,
    IR_CALL,
    IR_LABEL,
    IR_JUMP,
    IR_BRANCH,
    IR_RETURN,
    IR_MOV,
    IR_DECLARE,
    IR_CAST,
    IR_TRUNC32,
    IR_ADDR,
    IR_LOAD_MEM,
    IR_STORE_MEM,
    IR_TRUNC,
    /* FUNC_ADDR: destination (int), function_id (>= 0 internal,
     * -2 extern by name), int_value is the interpreter encoding of
     * the function pointer (id + 1 internal, negative for extern). */
    IR_FUNC_ADDR,
    /* INDIRECT_CALL: like CALL, plus source1 (function pointer
     * temp); function_id is -3 (internal) or -4 (extern "C"). */
    IR_INDIRECT_CALL,
    /* STR_ADDR: destination (int) is the address of string table
     * entry int_value (NUL-terminated bytes in the module table). */
    IR_STR_ADDR
} IrOp;
typedef struct {
    IrOp op;
    size_t line;
    size_t column;
    int destination;
    int source1;
    int source2;
    int label;
    int variable_id;
    int function_id;
    int is_int;
    int is_bool;
    int source_is_int;
    int source_is_bool;
    /* CONST only: int_value holds the exact bits of an integer
     * literal (constant_value may be a rounded double). */
    int const_int_exact;
    int64_t int_value;
    size_t array_length;
    double constant_value;
    char *name;
    UnaryOp unary_op;
    BinaryOp binary_op;
    int *arguments;
    size_t argument_count;
    size_t *argument_sizes;
    int *argument_classes;
    size_t return_size;
    int return_classes[2];
    int return_memory;
} IrInstruction;
/*
 * A capture binds a local variable id in the capturing function to a
 * variable id owned by an enclosing function (lexical parent chain).
 * The referenced slot is shared, never copied.
 */
typedef struct {
    int local_id;
    int function_id;
    int variable_id;
    int is_int;
    int is_bool;
} IrCapture;
typedef struct {
    int id;
    int lexical_parent_id;
    char *name;
    char **parameters;
    size_t parameter_count;
    int *parameter_ids;
    size_t *parameter_sizes;
    int *parameter_kinds;
    size_t return_size;
    int return_is_aggregate;
    IrCapture *captures;
    size_t capture_count;
    IrInstruction *instructions;
    size_t instruction_count;
} IrFunction;
typedef struct {
    IrFunction *functions;
    size_t function_count;
    char **strings;
    size_t *string_lengths;
    size_t string_count;
} IrModule;
IrModule *ir_module_new(void);
void ir_module_free(IrModule *module);
void ir_print(FILE *stream, const IrModule *module);
#endif
