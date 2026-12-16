/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <errno.h>
#include <stdio.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mir_interpreter.h"
#include "mir_validate.h"
#define MAX_STEPS 1000000ULL
#define MAX_CALL_DEPTH 256u
typedef struct {
    MirValueKind kind;
    int64_t integer;
    double floating;
} MirValue;
typedef struct ExecCtx ExecCtx;
typedef struct Frame {
    ExecCtx *ctx;
    const MirFunction *function;
    size_t function_index;
    struct Frame *parent_frame;
    int *reg_ids;
    size_t reg_count;
    MirValue *regs;
    unsigned char *reg_defined;
    MirValue *slots;
    unsigned char *slot_defined;
    size_t *slot_addresses;
    size_t memory_base;
} Frame;
struct ExecCtx {
    const MirModule *module;
    unsigned long long steps;
    Frame *top;
    MirInterpreterDiagnostic *diag;
    unsigned char *memory;
    size_t memory_size;
    size_t memory_used;
    size_t *string_addresses;
};
static int ctx_mem_ensure(ExecCtx *ctx, size_t needed_end){
    if (needed_end <= ctx->memory_size)
        return 1;
    size_t next_size = ctx->memory_size ? ctx->memory_size : 65536;
    while (next_size < needed_end){
        if (next_size > SIZE_MAX / 2)
            return 0;
        next_size *= 2;
    }
    unsigned char *next = realloc(ctx->memory, next_size);
    if (!next)
        return 0;
    memset(next + ctx->memory_size, 0, next_size - ctx->memory_size);
    ctx->memory = next;
    ctx->memory_size = next_size;
    return 1;
}
static size_t ctx_mem_alloc(ExecCtx *ctx, size_t size){
    size_t aligned = (ctx->memory_used + 7) & ~(size_t)7;
    if (!ctx_mem_ensure(ctx, aligned + size))
        return 0;
    ctx->memory_used = aligned + size;
    return aligned;
}
static int compare_ints(const void *a, const void *b){
    int left = *(const int *)a;
    int right = *(const int *)b;
    return (left > right) - (left < right);
}
static MirInterpreterStatus push_id(int **ids, size_t *count, size_t *capacity, int id){
    if (id < 0)
        return MIR_INTERPRETER_OK;
    if (*count == *capacity){
        size_t next_capacity = *capacity ? *capacity * 2 : 16;
        if (next_capacity < *capacity || next_capacity > SIZE_MAX / sizeof(**ids))
            return MIR_INTERPRETER_OUT_OF_MEMORY;
        int *next = realloc(*ids, next_capacity * sizeof(**ids));
        if (!next)
            return MIR_INTERPRETER_OUT_OF_MEMORY;
        *ids = next;
        *capacity = next_capacity;
    }
    (*ids)[(*count)++] = id;
    return MIR_INTERPRETER_OK;
}
static int is_definition_op(MirOp op){
    switch (op){
    case MIR_CONST_INT:
    case MIR_CONST_FLOAT:
    case MIR_MOV:
    case MIR_LOAD:
    case MIR_NEG:
    case MIR_NOT:
    case MIR_ADD:
    case MIR_SUB:
    case MIR_MUL:
    case MIR_DIV:
    case MIR_MOD:
    case MIR_POW:
    case MIR_CMP:
    case MIR_AND:
    case MIR_OR:
    case MIR_FTOI:
    case MIR_ITOF:
    case MIR_BTOI:
    case MIR_ITOB:
    case MIR_TRUNC32:
    case MIR_TRUNC:
    case MIR_ADDR:
    case MIR_LOAD_MEM:
    case MIR_CALL:
    case MIR_FUNC_ADDR:
    case MIR_STR_ADDR:
    case MIR_PHI:
    case MIR_INDIRECT_CALL:
        return 1;
    default:
        return 0;
    }
}
static MirInterpreterStatus collect_regs(const MirFunction *function, int **ids_out, size_t *count_out){
    int *ids = NULL;
    size_t count = 0;
    size_t capacity = 0;
    MirInterpreterStatus status = MIR_INTERPRETER_OK;
    for (size_t i = 0; i < function->parameter_count && status == MIR_INTERPRETER_OK; i++)
        status = push_id(&ids, &count, &capacity, function->parameters[i].vreg);
    for (size_t b = 0; b < function->block_count && status == MIR_INTERPRETER_OK; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count && status == MIR_INTERPRETER_OK; i++){
            const MirInstruction *instruction = &block->instructions[i];
            if (is_definition_op(instruction->op))
                status = push_id(&ids, &count, &capacity, instruction->destination);
            switch (instruction->op){
            case MIR_MOV:
            case MIR_STORE:
            case MIR_NEG:
            case MIR_NOT:
            case MIR_FTOI:
            case MIR_ITOF:
            case MIR_BTOI:
            case MIR_ITOB:
            case MIR_TRUNC32:
            case MIR_TRUNC:
            case MIR_LOAD_MEM:
            case MIR_BRANCH:
            case MIR_RETURN:
                if (status == MIR_INTERPRETER_OK)
                    status = push_id(&ids, &count, &capacity, instruction->source1);
                break;
            case MIR_ADD:
            case MIR_SUB:
            case MIR_MUL:
            case MIR_DIV:
            case MIR_MOD:
            case MIR_POW:
            case MIR_CMP:
            case MIR_AND:
            case MIR_OR:
            case MIR_STORE_MEM:
                if (status == MIR_INTERPRETER_OK)
                    status = push_id(&ids, &count, &capacity, instruction->source1);
                if (status == MIR_INTERPRETER_OK)
                    status = push_id(&ids, &count, &capacity, instruction->source2);
                break;
            case MIR_PHI:
            case MIR_CALL:
                for (size_t a = 0; a < instruction->argument_count && status == MIR_INTERPRETER_OK; a++)
                    status = push_id(&ids, &count, &capacity, instruction->arguments[a]);
                break;
            case MIR_INDIRECT_CALL:
                if (status == MIR_INTERPRETER_OK)
                    status = push_id(&ids, &count, &capacity, instruction->source1);
                for (size_t a = 0; a < instruction->argument_count && status == MIR_INTERPRETER_OK; a++)
                    status = push_id(&ids, &count, &capacity, instruction->arguments[a]);
                break;
            default:
                break;
            }
        }
    }
    if (status != MIR_INTERPRETER_OK){
        free(ids);
        return status;
    }
    if (count > 1)
        qsort(ids, count, sizeof(*ids), compare_ints);
    size_t unique = 0;
    for (size_t i = 0; i < count; i++){
        if (i == 0 || ids[i] != ids[i - 1])
            ids[unique++] = ids[i];
    }
    *ids_out = ids;
    *count_out = unique;
    return MIR_INTERPRETER_OK;
}
static int reg_column(const Frame *frame, int id){
    if (!frame->reg_count)
        return -1;
    const int *found = bsearch(&id, frame->reg_ids, frame->reg_count, sizeof(*frame->reg_ids), compare_ints);
    return found ? (int)(found - frame->reg_ids) : -1;
}
static MirInterpreterStatus reg_get(const Frame *frame, int id, MirValue *out){
    int column = reg_column(frame, id);
    if (column < 0 || !frame->reg_defined[column])
        return MIR_INTERPRETER_INVALID_REGISTER;
    *out = frame->regs[column];
    return MIR_INTERPRETER_OK;
}
static MirInterpreterStatus reg_set(Frame *frame, int id, MirValue value){
    int column = reg_column(frame, id);
    if (column < 0)
        return MIR_INTERPRETER_INVALID_REGISTER;
    frame->regs[column] = value;
    frame->reg_defined[column] = 1;
    return MIR_INTERPRETER_OK;
}
static int slot_index_by_id(const MirFunction *function, int slot_id){
    for (size_t i = 0; i < function->slot_count; i++){
        if (function->slots[i].slot_id == slot_id)
            return (int)i;
    }
    return -1;
}
static int slot_index_by_variable(const MirFunction *function, int variable_id){
    for (size_t i = 0; i < function->slot_count; i++){
        if (function->slots[i].variable_id == variable_id)
            return (int)i;
    }
    return -1;
}
static MirInterpreterStatus resolve_slot(Frame *frame, int slot_id, Frame **owner_out, size_t *index_out){
    for (size_t i = 0; i < frame->function->capture_count; i++){
        const MirCapture *capture = &frame->function->captures[i];
        if (capture->slot_id != slot_id)
            continue;
        for (Frame *ancestor = frame->parent_frame; ancestor; ancestor = ancestor->parent_frame){
            if (ancestor->function->id != capture->function_id)
                continue;
            int index = slot_index_by_variable(ancestor->function, capture->variable_id);
            if (index < 0)
                return MIR_INTERPRETER_INVALID_SLOT;
            return resolve_slot(ancestor, ancestor->function->slots[index].slot_id, owner_out, index_out);
        }
        return MIR_INTERPRETER_UNDEFINED_VARIABLE;
    }
    int index = slot_index_by_id(frame->function, slot_id);
    if (index < 0)
        return MIR_INTERPRETER_INVALID_SLOT;
    *owner_out = frame;
    *index_out = (size_t)index;
    return MIR_INTERPRETER_OK;
}
static MirValue value_from_memory(const unsigned char *bytes, MirValueKind kind){
    MirValue value;
    value.kind = kind;
    if (kind == MIR_VALUE_FLOAT){
        double stored = 0.0;
        memcpy(&stored, bytes, sizeof(stored));
        value.floating = stored;
        value.integer = 0;
    } else {
        int64_t stored = 0;
        memcpy(&stored, bytes, sizeof(stored));
        value.integer = kind == MIR_VALUE_BOOL ? (stored ? 1 : 0) : stored;
        value.floating = (double)value.integer;
    }
    return value;
}
static void value_to_memory(unsigned char *bytes, MirValue value){
    if (value.kind == MIR_VALUE_FLOAT){
        memcpy(bytes, &value.floating, sizeof(value.floating));
    } else {
        int64_t stored = value.kind == MIR_VALUE_BOOL ? (value.integer ? 1 : 0) : value.integer;
        memcpy(bytes, &stored, sizeof(stored));
    }
}
static MirInterpreterStatus slot_load(Frame *frame, int slot_id, MirValue *out){
    Frame *owner = NULL;
    size_t index = 0;
    MirInterpreterStatus status = resolve_slot(frame, slot_id, &owner, &index);
    if (status != MIR_INTERPRETER_OK)
        return status;
    if (!owner->slot_defined[index])
        return MIR_INTERPRETER_UNDEFINED_VARIABLE;
    if (owner->slot_addresses && owner->ctx && owner->ctx->memory){
        *out = value_from_memory(owner->ctx->memory + owner->slot_addresses[index], owner->function->slots[index].kind);
    } else {
        *out = owner->slots[index];
    }
    return MIR_INTERPRETER_OK;
}
static MirInterpreterStatus slot_store(Frame *frame, int slot_id, MirValue value){
    Frame *owner = NULL;
    size_t index = 0;
    MirInterpreterStatus status = resolve_slot(frame, slot_id, &owner, &index);
    if (status != MIR_INTERPRETER_OK)
        return status;
    if (value.kind != owner->function->slots[index].kind)
        return MIR_INTERPRETER_RUNTIME_ERROR;
    owner->slots[index] = value;
    owner->slot_defined[index] = 1;
    if (owner->slot_addresses && owner->ctx && owner->ctx->memory)
        value_to_memory(owner->ctx->memory + owner->slot_addresses[index], value);
    return MIR_INTERPRETER_OK;
}
static void frame_free(Frame *frame){
    free(frame->reg_ids);
    free(frame->regs);
    free(frame->reg_defined);
    free(frame->slots);
    free(frame->slot_defined);
    free(frame->slot_addresses);
}
static MirValue make_int(int64_t value){
    MirValue out;
    out.kind = MIR_VALUE_INT;
    out.integer = value;
    out.floating = 0.0;
    return out;
}
static MirValue make_bool(int value){
    MirValue out;
    out.kind = MIR_VALUE_BOOL;
    out.integer = value ? 1 : 0;
    out.floating = value ? 1.0 : 0.0;
    return out;
}
static MirValue make_float(double value){
    MirValue out;
    out.kind = MIR_VALUE_FLOAT;
    out.integer = 0;
    out.floating = value;
    return out;
}
static int truthy(MirValue value){
    return value.kind != MIR_VALUE_FLOAT ? value.integer != 0 : value.floating != 0.0;
}
static MirInterpreterStatus apply_float_arith(MirOp op, double left, double right, double *result){
    double value = 0.0;
    switch (op){
    case MIR_ADD: value = left + right; break;
    case MIR_SUB: value = left - right; break;
    case MIR_MUL: value = left * right; break;
    case MIR_DIV:
        if (right == 0.0)
            return MIR_INTERPRETER_RUNTIME_ERROR;
        value = left / right;
        break;
    case MIR_POW:
        errno = 0;
        value = pow(left, right);
        if (errno == EDOM || errno == ERANGE)
            return MIR_INTERPRETER_RUNTIME_ERROR;
        break;
    case MIR_AND: value = left != 0.0 && right != 0.0 ? 1.0 : 0.0; break;
    case MIR_OR: value = left != 0.0 || right != 0.0 ? 1.0 : 0.0; break;
    default:
        return MIR_INTERPRETER_INVALID_MIR;
    }
    if (!isfinite(value))
        return MIR_INTERPRETER_RUNTIME_ERROR;
    *result = value;
    return MIR_INTERPRETER_OK;
}
static MirInterpreterStatus apply_int_arith(MirOp op, int64_t left, int64_t right, int64_t *result){
    /* Integer overflow wraps (two's complement), matching native
     * code and the IR interpreter: the arithmetic is done in
     * unsigned space so the compiler's own C code has no undefined
     * behavior. Division by zero is a runtime error here and a
     * hardware trap natively (documented divergence). */
    switch (op){
    case MIR_ADD:
        *result = (int64_t)((uint64_t)left + (uint64_t)right);
        return MIR_INTERPRETER_OK;
    case MIR_SUB:
        *result = (int64_t)((uint64_t)left - (uint64_t)right);
        return MIR_INTERPRETER_OK;
    case MIR_MUL:
        *result = (int64_t)((uint64_t)left * (uint64_t)right);
        return MIR_INTERPRETER_OK;
    case MIR_DIV:
        if (right == 0 || (left == INT64_MIN && right == -1))
            return MIR_INTERPRETER_RUNTIME_ERROR;
        *result = left / right;
        return MIR_INTERPRETER_OK;
    case MIR_MOD:
        if (right == 0)
            return MIR_INTERPRETER_RUNTIME_ERROR;
        *result = right == -1 ? 0 : left % right;
        return MIR_INTERPRETER_OK;
    case MIR_AND:
        *result = left != 0 && right != 0 ? 1 : 0;
        return MIR_INTERPRETER_OK;
    case MIR_OR:
        *result = left != 0 || right != 0 ? 1 : 0;
        return MIR_INTERPRETER_OK;
    default:
        return MIR_INTERPRETER_INVALID_MIR;
    }
}
static int compare_values(BinaryOp op, MirValue left, MirValue right, int *result){
    int outcome = 0;
    switch (op){
    case BINARY_EQ: outcome = left.kind != MIR_VALUE_FLOAT ? left.integer == right.integer : left.floating == right.floating; break;
    case BINARY_NE: outcome = left.kind != MIR_VALUE_FLOAT ? left.integer != right.integer : left.floating != right.floating; break;
    case BINARY_LT: outcome = left.kind != MIR_VALUE_FLOAT ? left.integer < right.integer : left.floating < right.floating; break;
    case BINARY_LE: outcome = left.kind != MIR_VALUE_FLOAT ? left.integer <= right.integer : left.floating <= right.floating; break;
    case BINARY_GT: outcome = left.kind != MIR_VALUE_FLOAT ? left.integer > right.integer : left.floating > right.floating; break;
    case BINARY_GE: outcome = left.kind != MIR_VALUE_FLOAT ? left.integer >= right.integer : left.floating >= right.floating; break;
    default: return 0;
    }
    *result = outcome;
    return 1;
}
typedef double (*MathFunction)(double);
static const struct {
    const char *name;
    MathFunction function;
} builtin_functions[] = {
    {"sin", sin}, {"cos", cos}, {"tan", tan}, {"asin", asin},
    {"acos", acos}, {"atan", atan}, {"sqrt", sqrt}, {"abs", fabs},
    {"log", log}, {"log10", log10}, {"log2", log2}, {"exp", exp},
    {"floor", floor}, {"ceil", ceil}, {"round", round}
};
static int try_builtin(const char *name, const double *arguments, size_t argument_count, double *result, MirInterpreterStatus *status){
    if (strcmp(name, "panic") == 0){
        if (argument_count != 1){
            *status = MIR_INTERPRETER_INVALID_ARGUMENT_COUNT;
            return 1;
        }
        if (arguments[0] == 0.0){
            *status = MIR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        *result = arguments[0];
        *status = MIR_INTERPRETER_OK;
        return 1;
    }
    if (strcmp(name, "input") == 0){
        if (argument_count != 0){
            *status = MIR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        char buffer[256];
        if (!fgets(buffer, sizeof(buffer), stdin)){
            *status = MIR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        char *end = NULL;
        double value = strtod(buffer, &end);
        if (end == buffer || !isfinite(value)){
            *status = MIR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        *result = value;
        *status = MIR_INTERPRETER_OK;
        return 1;
    }
    if (strcmp(name, "print") == 0){
        if (argument_count != 1){
            *status = MIR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        printf("%.17g\n", arguments[0]);
        fflush(stdout);
        *result = arguments[0];
        *status = MIR_INTERPRETER_OK;
        return 1;
    }
    if (strcmp(name, "pow") == 0){
        if (argument_count != 2){
            *status = MIR_INTERPRETER_INVALID_ARGUMENT_COUNT;
            return 1;
        }
        errno = 0;
        double value = pow(arguments[0], arguments[1]);
        if (errno == EDOM || errno == ERANGE || !isfinite(value)){
            *status = MIR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        *result = value;
        *status = MIR_INTERPRETER_OK;
        return 1;
    }
    for (size_t i = 0; i < sizeof(builtin_functions) / sizeof(builtin_functions[0]); i++){
        if (strcmp(name, builtin_functions[i].name) != 0)
            continue;
        if (argument_count != 1){
            *status = MIR_INTERPRETER_INVALID_ARGUMENT_COUNT;
            return 1;
        }
        errno = 0;
        double value = builtin_functions[i].function(arguments[0]);
        if (errno == EDOM || errno == ERANGE || !isfinite(value)){
            *status = MIR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        *result = value;
        *status = MIR_INTERPRETER_OK;
        return 1;
    }
    return 0;
}
static MirInterpreterStatus execute_function(ExecCtx *ctx, const MirFunction *function, size_t function_index, const MirValue *arguments, size_t argument_count, unsigned depth, MirValue *result);
static MirInterpreterStatus call_function(ExecCtx *ctx, int function_id, const char *name, const MirValue *arguments, size_t argument_count, unsigned depth, MirValue *result){
    if (function_id < -2)
        return MIR_INTERPRETER_INVALID_MIR;
    if (function_id == -2){
        /* External C calls have no interpreter semantics. */
        return MIR_INTERPRETER_RUNTIME_ERROR;
    }
    if (function_id < 0){
        double *values = NULL;
        if (argument_count){
            if (argument_count > SIZE_MAX / sizeof(*values))
                return MIR_INTERPRETER_OUT_OF_MEMORY;
            values = malloc(argument_count * sizeof(*values));
            if (!values)
                return MIR_INTERPRETER_OUT_OF_MEMORY;
            for (size_t i = 0; i < argument_count; i++){
                if (arguments[i].kind != MIR_VALUE_FLOAT){
                    free(values);
                    return MIR_INTERPRETER_RUNTIME_ERROR;
                }
                values[i] = arguments[i].floating;
            }
        }
        MirInterpreterStatus status = MIR_INTERPRETER_UNDEFINED_FUNCTION;
        double value = 0.0;
        int handled = try_builtin(name, values, argument_count, &value, &status);
        free(values);
        if (!handled)
            return MIR_INTERPRETER_UNDEFINED_FUNCTION;
        if (status == MIR_INTERPRETER_OK)
            *result = make_float(value);
        return status;
    }
    size_t function_index = 0;
    int found = 0;
    for (size_t i = 0; i < ctx->module->function_count; i++){
        if (ctx->module->functions[i].id == function_id){
            function_index = i;
            found = 1;
            break;
        }
    }
    if (!found)
        return MIR_INTERPRETER_UNDEFINED_FUNCTION;
    const MirFunction *function = &ctx->module->functions[function_index];
    if (argument_count != function->parameter_count)
        return MIR_INTERPRETER_INVALID_ARGUMENT_COUNT;
    if (depth >= MAX_CALL_DEPTH)
        return MIR_INTERPRETER_RECURSION_LIMIT;
    for (size_t i = 0; i < argument_count; i++){
        if (arguments[i].kind != function->parameters[i].kind)
            return MIR_INTERPRETER_RUNTIME_ERROR;
    }
    return execute_function(ctx, function, function_index, arguments, argument_count, depth + 1, result);
}
static MirInterpreterStatus execute_function(ExecCtx *ctx, const MirFunction *function, size_t function_index, const MirValue *arguments, size_t argument_count, unsigned depth, MirValue *result){
    (void)depth;
    Frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.function = function;
    frame.function_index = function_index;
    frame.ctx = ctx;
    MirInterpreterStatus status = collect_regs(function, &frame.reg_ids, &frame.reg_count);
    if (status != MIR_INTERPRETER_OK)
        return status;
    if (frame.reg_count > SIZE_MAX / sizeof(*frame.regs)){
        frame_free(&frame);
        return MIR_INTERPRETER_OUT_OF_MEMORY;
    }
    if (frame.reg_count){
        frame.regs = calloc(frame.reg_count, sizeof(*frame.regs));
        frame.reg_defined = calloc(frame.reg_count, sizeof(*frame.reg_defined));
        if (!frame.regs || !frame.reg_defined){
            frame_free(&frame);
            return MIR_INTERPRETER_OUT_OF_MEMORY;
        }
        for (size_t i = 0; i < frame.reg_count; i++)
            frame.regs[i] = make_float(0.0);
    }
    if (function->slot_count > SIZE_MAX / sizeof(*frame.slots)){
        frame_free(&frame);
        return MIR_INTERPRETER_OUT_OF_MEMORY;
    }
    if (function->slot_count){
        frame.slots = calloc(function->slot_count, sizeof(*frame.slots));
        frame.slot_defined = calloc(function->slot_count, sizeof(*frame.slot_defined));
        if (!frame.slots || !frame.slot_defined){
            frame_free(&frame);
            return MIR_INTERPRETER_OUT_OF_MEMORY;
        }
        for (size_t i = 0; i < function->slot_count; i++)
            frame.slots[i] = make_float(0.0);
        frame.slot_addresses = calloc(function->slot_count, sizeof(*frame.slot_addresses));
        if (!frame.slot_addresses){
            frame_free(&frame);
            return MIR_INTERPRETER_OUT_OF_MEMORY;
        }
        frame.ctx = ctx;
        frame.memory_base = ctx->memory_used;
        for (size_t i = 0; i < function->slot_count && status == MIR_INTERPRETER_OK; i++){
            size_t elements = function->slots[i].array_length ? function->slots[i].array_length : 1;
            frame.slot_addresses[i] = ctx_mem_alloc(ctx, elements * 8);
            if (!frame.slot_addresses[i])
                status = MIR_INTERPRETER_OUT_OF_MEMORY;
        }
        if (status != MIR_INTERPRETER_OK){
            ctx->memory_used = frame.memory_base;
            frame_free(&frame);
            return status;
        }
    }
    for (size_t i = 0; i < argument_count && status == MIR_INTERPRETER_OK; i++)
        status = reg_set(&frame, function->parameters[i].vreg, arguments[i]);
    if (status == MIR_INTERPRETER_OK){
        frame.parent_frame = ctx->top;
        ctx->top = &frame;
    }
    size_t block_id = 0;
    size_t pc = 0;
    int prev_block_id = -1;
    int returned = 0;
    while (status == MIR_INTERPRETER_OK && !returned){
        if (block_id >= function->block_count){
            status = MIR_INTERPRETER_INVALID_MIR;
            break;
        }
        const MirBasicBlock *block = &function->blocks[block_id];
        if (pc >= block->instruction_count){
            status = MIR_INTERPRETER_INVALID_MIR;
            break;
        }
        if (++ctx->steps > MAX_STEPS){
            status = MIR_INTERPRETER_LOOP_LIMIT;
            break;
        }
        const MirInstruction *instruction = &block->instructions[pc];
        if (ctx->diag){
            ctx->diag->function_index = frame.function_index;
            ctx->diag->block_id = block_id;
            ctx->diag->instruction_index = pc;
            ctx->diag->line = instruction->line;
            ctx->diag->column = instruction->column;
        }
        if (pc == 0 && instruction->op == MIR_PHI){
            /* Phis execute in parallel on entry, using the value
             * arriving from the predecessor block. */
            size_t phi_count = 0;
            while (phi_count < block->instruction_count &&
                   block->instructions[phi_count].op == MIR_PHI)
                phi_count++;
            MirValue *values = malloc(phi_count * sizeof(*values));
            if (!values){
                status = MIR_INTERPRETER_OUT_OF_MEMORY;
                break;
            }
            size_t pred_index = 0;
            int found_pred = 0;
            for (size_t p = 0; p < block->predecessor_count; p++){
                if (block->predecessor_ids[p] == prev_block_id){
                    pred_index = p;
                    found_pred = 1;
                }
            }
            if (!found_pred)
                status = MIR_INTERPRETER_INVALID_MIR;
            for (size_t k = 0; k < phi_count && status == MIR_INTERPRETER_OK; k++){
                const MirInstruction *phi = &block->instructions[k];
                if (phi->argument_count != block->predecessor_count)
                    status = MIR_INTERPRETER_INVALID_MIR;
                else
                    status = reg_get(&frame, phi->arguments[pred_index], &values[k]);
            }
            for (size_t k = 0; k < phi_count && status == MIR_INTERPRETER_OK; k++)
                status = reg_set(&frame, block->instructions[k].destination, values[k]);
            free(values);
            pc = phi_count;
            ctx->steps += phi_count;
            if (status == MIR_INTERPRETER_OK)
                continue;
            break;
        }
        switch (instruction->op){
        case MIR_ADDR: {
            Frame *owner = NULL;
            size_t slot_index = 0;
            status = resolve_slot(&frame, instruction->slot_id, &owner, &slot_index);
            if (status == MIR_INTERPRETER_OK)
                status = reg_set(&frame, instruction->destination, make_int((int64_t)owner->slot_addresses[slot_index]));
            pc++;
            break;
        }
        case MIR_STR_ADDR: {
            if (instruction->int_value < 0 || (size_t)instruction->int_value >= ctx->module->string_count || !ctx->string_addresses)
                status = MIR_INTERPRETER_RUNTIME_ERROR;
            else
                status = reg_set(&frame, instruction->destination, make_int((int64_t)ctx->string_addresses[instruction->int_value]));
            pc++;
            break;
        }
        case MIR_LOAD_MEM: {
            MirValue address_value;
            status = reg_get(&frame, instruction->source1, &address_value);
            if (status == MIR_INTERPRETER_OK){
                if (instruction->int_value == 1 || instruction->int_value == 2){
                    if (address_value.kind == MIR_VALUE_FLOAT || address_value.integer <= 0 ||
                        (size_t)address_value.integer + 1 > ctx->memory_used)
                        status = MIR_INTERPRETER_RUNTIME_ERROR;
                    else
                        status = reg_set(&frame, instruction->destination,
                            make_int(instruction->int_value == 1
                                ? (int64_t)(int8_t)ctx->memory[(size_t)address_value.integer]
                                : (int64_t)ctx->memory[(size_t)address_value.integer]));
                } else if (address_value.kind == MIR_VALUE_FLOAT || address_value.integer <= 0 ||
                    (size_t)address_value.integer + 8 > ctx->memory_used)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else
                    status = reg_set(&frame, instruction->destination,
                        value_from_memory(ctx->memory + (size_t)address_value.integer, instruction->kind));
            }
            pc++;
            break;
        }
        case MIR_STORE_MEM: {
            MirValue address_value;
            MirValue stored_value;
            status = reg_get(&frame, instruction->source2, &address_value);
            if (status == MIR_INTERPRETER_OK)
                status = reg_get(&frame, instruction->source1, &stored_value);
            if (status == MIR_INTERPRETER_OK){
                if (instruction->int_value == 1 || instruction->int_value == 2){
                    if (address_value.kind == MIR_VALUE_FLOAT || address_value.integer <= 0 ||
                        (size_t)address_value.integer + 1 > ctx->memory_used || stored_value.kind != instruction->kind)
                        status = MIR_INTERPRETER_RUNTIME_ERROR;
                    else
                        ctx->memory[(size_t)address_value.integer] = (unsigned char)stored_value.integer;
                } else if (address_value.kind == MIR_VALUE_FLOAT || address_value.integer <= 0 ||
                    (size_t)address_value.integer + 8 > ctx->memory_used)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else if (stored_value.kind != instruction->kind)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else
                    value_to_memory(ctx->memory + (size_t)address_value.integer, stored_value);
            }
            pc++;
            break;
        }
        case MIR_CONST_INT:
            status = reg_set(&frame, instruction->destination, instruction->kind == MIR_VALUE_BOOL ? make_bool(instruction->int_value != 0) : make_int(instruction->int_value));
            pc++;
            break;
        case MIR_CONST_FLOAT:
            if (!isfinite(instruction->float_value))
                status = MIR_INTERPRETER_RUNTIME_ERROR;
            else
                status = reg_set(&frame, instruction->destination, make_float(instruction->float_value));
            pc++;
            break;
        case MIR_MOV: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK)
                status = reg_set(&frame, instruction->destination, value);
            pc++;
            break;
        }
        case MIR_LOAD: {
            MirValue value;
            status = slot_load(&frame, instruction->slot_id, &value);
            if (status == MIR_INTERPRETER_OK)
                status = reg_set(&frame, instruction->destination, value);
            pc++;
            break;
        }
        case MIR_STORE: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK)
                status = slot_store(&frame, instruction->slot_id, value);
            pc++;
            break;
        }
        case MIR_NEG:
        case MIR_NOT: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK){
                if (instruction->op == MIR_NEG){
                    if (value.kind == MIR_VALUE_BOOL){
                        status = reg_set(&frame, instruction->destination, make_bool(value.integer == 0));
                    } else if (value.kind == MIR_VALUE_INT){
                        status = reg_set(&frame, instruction->destination, make_int((int64_t)(0ULL - (uint64_t)value.integer)));
                    } else {
                        double negated = -value.floating;
                        if (!isfinite(negated))
                            status = MIR_INTERPRETER_RUNTIME_ERROR;
                        else
                            status = reg_set(&frame, instruction->destination, make_float(negated));
                    }
                } else if (value.kind == MIR_VALUE_BOOL) {
                    status = reg_set(&frame, instruction->destination, make_bool(value.integer == 0));
                } else if (value.kind == MIR_VALUE_INT) {
                    status = reg_set(&frame, instruction->destination, make_int(value.integer == 0 ? 1 : 0));
                } else {
                    status = reg_set(&frame, instruction->destination, make_float(value.floating == 0.0 ? 1.0 : 0.0));
                }
            }
            pc++;
            break;
        }
        case MIR_ADD:
        case MIR_SUB:
        case MIR_MUL:
        case MIR_DIV:
        case MIR_MOD:
        case MIR_POW:
        case MIR_AND:
        case MIR_OR: {
            MirValue left;
            MirValue right;
            status = reg_get(&frame, instruction->source1, &left);
            if (status == MIR_INTERPRETER_OK)
                status = reg_get(&frame, instruction->source2, &right);
            if (status == MIR_INTERPRETER_OK){
                if (left.kind != right.kind){
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                } else if (left.kind == MIR_VALUE_BOOL){
                    int64_t int_value = 0;
                    status = apply_int_arith(instruction->op, left.integer, right.integer, &int_value);
                    if (status == MIR_INTERPRETER_OK)
                        status = reg_set(&frame, instruction->destination, make_bool(int_value != 0));
                } else if (left.kind == MIR_VALUE_INT){
                    int64_t value = 0;
                    if (instruction->op == MIR_POW)
                        status = MIR_INTERPRETER_RUNTIME_ERROR;
                    else {
                        status = apply_int_arith(instruction->op, left.integer, right.integer, &value);
                        if (status == MIR_INTERPRETER_OK)
                            status = reg_set(&frame, instruction->destination, make_int(value));
                    }
                } else {
                    double value = 0.0;
                    status = apply_float_arith(instruction->op, left.floating, right.floating, &value);
                    if (status == MIR_INTERPRETER_OK)
                        status = reg_set(&frame, instruction->destination, make_float(value));
                }
            }
            pc++;
            break;
        }
        case MIR_CMP: {
            MirValue left;
            MirValue right;
            status = reg_get(&frame, instruction->source1, &left);
            if (status == MIR_INTERPRETER_OK)
                status = reg_get(&frame, instruction->source2, &right);
            if (status == MIR_INTERPRETER_OK){
                int outcome = 0;
                if (left.kind != right.kind)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else if (!compare_values(instruction->binary_op, left, right, &outcome))
                    status = MIR_INTERPRETER_INVALID_MIR;
                else if (instruction->kind == MIR_VALUE_BOOL)
                    status = reg_set(&frame, instruction->destination, make_bool(outcome != 0));
                else
                    status = reg_set(&frame, instruction->destination, make_int(outcome ? 1 : 0));
            }
            pc++;
            break;
        }
        case MIR_FTOI: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK){
                if (value.kind != MIR_VALUE_FLOAT || !isfinite(value.floating) || value.floating >= 9223372036854775808.0 || value.floating < -9223372036854775808.0)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else
                    status = reg_set(&frame, instruction->destination, make_int((int64_t)value.floating));
            }
            pc++;
            break;
        }
        case MIR_ITOF: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK){
                if (value.kind != MIR_VALUE_INT && value.kind != MIR_VALUE_BOOL)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else
                    status = reg_set(&frame, instruction->destination, make_float(value.kind == MIR_VALUE_BOOL ? (value.integer ? 1.0 : 0.0) : (double)value.integer));
            }
            pc++;
            break;
        }
        case MIR_TRUNC: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK){
                if (value.kind != MIR_VALUE_INT)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else {
                    int width = (int)(instruction->int_value & 0xFF);
                    int is_unsigned = (int)((instruction->int_value >> 8) & 1);
                    uint64_t bits = (uint64_t)value.integer & (width >= 64 ? ~0ULL : ((1ULL << width) - 1ULL));
                    int64_t truncated = is_unsigned ? (int64_t)bits
                        : (width < 64 && (bits & (1ULL << (width - 1)))) ? (int64_t)(bits | ~((1ULL << width) - 1ULL)) : (int64_t)bits;
                    status = reg_set(&frame, instruction->destination, make_int(truncated));
                }
            }
            pc++;
            break;
        }
        case MIR_TRUNC32: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK){
                if (value.kind != MIR_VALUE_INT)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else {
                    uint32_t bits = (uint32_t)value.integer;
                    int64_t truncated = bits <= 2147483647u ? (int64_t)bits : (int64_t)bits - 4294967296LL;
                    status = reg_set(&frame, instruction->destination, make_int(truncated));
                }
            }
            pc++;
            break;
        }
        case MIR_BTOI: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK){
                if (value.kind != MIR_VALUE_BOOL)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else
                    status = reg_set(&frame, instruction->destination, make_int(value.integer));
            }
            pc++;
            break;
        }
        case MIR_ITOB: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK)
                status = reg_set(&frame, instruction->destination, make_bool(truthy(value)));
            pc++;
            break;
        }
        case MIR_FUNC_ADDR: {
            status = reg_set(&frame, instruction->destination, make_int(instruction->int_value));
            pc++;
            break;
        }
        case MIR_INDIRECT_CALL:
        case MIR_CALL: {
            MirValue *values = NULL;
            if (instruction->argument_count){
                if (instruction->argument_count > SIZE_MAX / sizeof(*values)){
                    status = MIR_INTERPRETER_OUT_OF_MEMORY;
                    break;
                }
                values = malloc(instruction->argument_count * sizeof(*values));
                if (!values){
                    status = MIR_INTERPRETER_OUT_OF_MEMORY;
                    break;
                }
                for (size_t a = 0; a < instruction->argument_count && status == MIR_INTERPRETER_OK; a++)
                    status = reg_get(&frame, instruction->arguments[a], &values[a]);
            }
            MirValue value = make_float(0.0);
            if (status == MIR_INTERPRETER_OK && instruction->op == MIR_INDIRECT_CALL){
                MirValue fp_value;
                status = reg_get(&frame, instruction->source1, &fp_value);
                if (status == MIR_INTERPRETER_OK){
                    if (fp_value.kind != MIR_VALUE_INT || fp_value.integer <= 0)
                        status = MIR_INTERPRETER_RUNTIME_ERROR;
                    else
                        status = call_function(ctx, (int)(fp_value.integer - 1), instruction->name, values, instruction->argument_count, depth, &value);
                }
            } else if (status == MIR_INTERPRETER_OK && instruction->function_id == -1 && instruction->name &&
                       (strcmp(instruction->name, "alloc") == 0 || strcmp(instruction->name, "free") == 0)){
                if (instruction->argument_count != 1){
                    status = MIR_INTERPRETER_INVALID_ARGUMENT_COUNT;
                } else if (strcmp(instruction->name, "free") == 0){
                    value = make_int(0);
                } else if (values[0].kind != MIR_VALUE_INT || values[0].integer <= 0){
                    value = make_int(0);
                } else {
                    size_t address = ctx_mem_alloc(ctx, (size_t)values[0].integer);
                    if (!address)
                        status = MIR_INTERPRETER_OUT_OF_MEMORY;
                    else {
                        memset(ctx->memory + address, 0, (size_t)values[0].integer);
                        value = make_int((int64_t)address);
                    }
                }
            } else if (status == MIR_INTERPRETER_OK)
                status = call_function(ctx, instruction->function_id, instruction->name, values, instruction->argument_count, depth, &value);
            free(values);
            if (status == MIR_INTERPRETER_OK)
                status = reg_set(&frame, instruction->destination, value);
            pc++;
            break;
        }
        case MIR_JUMP:
            if (instruction->label_id < 0 || (size_t)instruction->label_id >= function->block_count)
                status = MIR_INTERPRETER_INVALID_MIR;
            else {
                prev_block_id = (int)block_id;
                block_id = (size_t)instruction->label_id;
                pc = 0;
            }
            break;
        case MIR_BRANCH: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK){
                if (instruction->label_id < 0 || (size_t)instruction->label_id >= function->block_count){
                    status = MIR_INTERPRETER_INVALID_MIR;
                } else if (truthy(value)) {
                    prev_block_id = (int)block_id;
                    block_id = (size_t)instruction->label_id;
                    pc = 0;
                } else if (block_id + 1 >= function->block_count) {
                    status = MIR_INTERPRETER_INVALID_MIR;
                } else {
                    prev_block_id = (int)block_id;
                    block_id++;
                    pc = 0;
                }
            }
            break;
        }
        case MIR_RETURN: {
            MirValue value;
            status = reg_get(&frame, instruction->source1, &value);
            if (status == MIR_INTERPRETER_OK){
                if (value.kind != function->return_kind)
                    status = MIR_INTERPRETER_RUNTIME_ERROR;
                else {
                    *result = value;
                    returned = 1;
                }
            }
            break;
        }
        default:
            status = MIR_INTERPRETER_INVALID_MIR;
            break;
        }
    }
    if (status == MIR_INTERPRETER_OK && !returned)
        status = MIR_INTERPRETER_INVALID_MIR;
    if (ctx->top == &frame)
        ctx->top = frame.parent_frame;
    ctx->memory_used = frame.memory_base;
    frame_free(&frame);
    return status;
}
static const MirFunction *find_main(const MirModule *module, size_t *index_out){
    for (size_t i = 0; i < module->function_count; i++){
        if (module->functions[i].name && strcmp(module->functions[i].name, "main") == 0){
            *index_out = i;
            return &module->functions[i];
        }
    }
    return NULL;
}
MirInterpreterStatus mir_interpret_diag(const MirModule *module, double *result, MirInterpreterDiagnostic *diagnostic){
    if (diagnostic){
        memset(diagnostic, 0, sizeof(*diagnostic));
        diagnostic->function_index = SIZE_MAX;
        diagnostic->block_id = SIZE_MAX;
        diagnostic->instruction_index = SIZE_MAX;
    }
    if (!result){
        if (diagnostic)
            diagnostic->status = MIR_INTERPRETER_INVALID_MODULE;
        return MIR_INTERPRETER_INVALID_MODULE;
    }
    *result = 0.0;
    if (!module){
        if (diagnostic)
            diagnostic->status = MIR_INTERPRETER_INVALID_MODULE;
        return MIR_INTERPRETER_INVALID_MODULE;
    }
    MirValidateStatus validated = mir_validate(module);
    if (validated == MIR_VALID_OUT_OF_MEMORY){
        if (diagnostic)
            diagnostic->status = MIR_INTERPRETER_OUT_OF_MEMORY;
        return MIR_INTERPRETER_OUT_OF_MEMORY;
    }
    if (validated != MIR_VALID_OK){
        if (diagnostic)
            diagnostic->status = MIR_INTERPRETER_INVALID_MIR;
        return MIR_INTERPRETER_INVALID_MIR;
    }
    size_t main_index = 0;
    const MirFunction *main_function = find_main(module, &main_index);
    if (!main_function){
        if (diagnostic)
            diagnostic->status = MIR_INTERPRETER_UNDEFINED_FUNCTION;
        return MIR_INTERPRETER_UNDEFINED_FUNCTION;
    }
    if (main_function->parameter_count){
        if (diagnostic)
            diagnostic->status = MIR_INTERPRETER_INVALID_ARGUMENT_COUNT;
        return MIR_INTERPRETER_INVALID_ARGUMENT_COUNT;
    }
    ExecCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.module = module;
    ctx.diag = diagnostic;
    ctx.memory_size = 65536;
    ctx.memory_used = 16;
    ctx.memory = calloc(ctx.memory_size, 1);
    if (!ctx.memory){
        if (diagnostic)
            diagnostic->status = MIR_INTERPRETER_OUT_OF_MEMORY;
        return MIR_INTERPRETER_OUT_OF_MEMORY;
    }
    if (module->string_count){
        ctx.string_addresses = calloc(module->string_count, sizeof(*ctx.string_addresses));
        if (!ctx.string_addresses){
            free(ctx.memory);
            if (diagnostic)
                diagnostic->status = MIR_INTERPRETER_OUT_OF_MEMORY;
            return MIR_INTERPRETER_OUT_OF_MEMORY;
        }
        for (size_t i = 0; i < module->string_count; i++){
            size_t address = ctx_mem_alloc(&ctx, module->string_lengths[i] + 1);
            if (!address)
                break;
            ctx.string_addresses[i] = address;
            memcpy(ctx.memory + address, module->strings[i], module->string_lengths[i]);
            ctx.memory[address + module->string_lengths[i]] = 0;
        }
    }
    MirValue value = make_float(0.0);
    MirInterpreterStatus status = execute_function(&ctx, main_function, main_index, NULL, 0, 0, &value);
    free(ctx.string_addresses);
    free(ctx.memory);
    if (status == MIR_INTERPRETER_OK)
        *result = value.kind != MIR_VALUE_FLOAT ? (double)value.integer : value.floating;
    if (diagnostic && diagnostic->status == MIR_INTERPRETER_OK)
        diagnostic->status = status;
    return status;
}
MirInterpreterStatus mir_interpret(const MirModule *module, double *result){
    return mir_interpret_diag(module, result, NULL);
}
const char *mir_interpreter_status_string(MirInterpreterStatus status){
    switch (status){
    case MIR_INTERPRETER_OK: return "ok";
    case MIR_INTERPRETER_INVALID_MODULE: return "invalid module";
    case MIR_INTERPRETER_INVALID_MIR: return "invalid MIR";
    case MIR_INTERPRETER_INVALID_REGISTER: return "invalid register";
    case MIR_INTERPRETER_INVALID_SLOT: return "invalid slot";
    case MIR_INTERPRETER_UNDEFINED_VARIABLE: return "undefined variable";
    case MIR_INTERPRETER_UNDEFINED_FUNCTION: return "undefined function";
    case MIR_INTERPRETER_INVALID_ARGUMENT_COUNT: return "invalid argument count";
    case MIR_INTERPRETER_RUNTIME_ERROR: return "runtime error";
    case MIR_INTERPRETER_LOOP_LIMIT: return "loop limit exceeded";
    case MIR_INTERPRETER_RECURSION_LIMIT: return "recursion limit exceeded";
    case MIR_INTERPRETER_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
