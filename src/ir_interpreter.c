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
#include "ir_interpreter.h"
#include "ir_validate.h"
#define MAX_STEPS 1000000ULL
#define MAX_CALL_DEPTH 256u
typedef struct {
    int label;
    size_t index;
} LabelEntry;
typedef struct ExecCtx ExecCtx;
typedef struct Frame {
    ExecCtx *ctx;
    const IrFunction *function;
    size_t function_index;
    struct Frame *parent_frame;
    int *temp_ids;
    size_t temp_count;
    double *temps;
    int64_t *itemps;
    unsigned char *temp_is_int;
    LabelEntry *labels;
    size_t label_count;
    int *variable_ids;
    size_t variable_count;
    double *variable_values;
    size_t *var_addresses;
    size_t memory_base;
    int64_t *variable_ivars;
    unsigned char *variable_is_int;
    unsigned char *variable_defined;
} Frame;
struct ExecCtx {
    const IrModule *module;
    unsigned long long steps;
    Frame *top;
    IrInterpreterDiagnostic *diag;
    unsigned char *memory;
    size_t memory_size;
    size_t memory_used;
    size_t *string_addresses;
};
static int ctx_mem_ensure(ExecCtx *ctx, size_t needed_end);
static size_t ctx_mem_alloc(ExecCtx *ctx, size_t size);
static int compare_ints(const void *a, const void *b){
    int left = *(const int *)a;
    int right = *(const int *)b;
    return (left > right) - (left < right);
}
static int compare_labels(const void *a, const void *b){
    const LabelEntry *left = a;
    const LabelEntry *right = b;
    if (left->label < right->label)
        return -1;
    if (left->label > right->label)
        return 1;
    return 0;
}
static IrInterpreterStatus push_temp(int **ids, size_t *count, size_t *capacity, int id){
    if (*count == *capacity){
        size_t next_capacity = *capacity ? *capacity * 2 : 16;
        if (next_capacity < *capacity || next_capacity > SIZE_MAX / sizeof(**ids))
            return IR_INTERPRETER_OUT_OF_MEMORY;
        int *next = realloc(*ids, next_capacity * sizeof(**ids));
        if (!next)
            return IR_INTERPRETER_OUT_OF_MEMORY;
        *ids = next;
        *capacity = next_capacity;
    }
    (*ids)[(*count)++] = id;
    return IR_INTERPRETER_OK;
}
static int instruction_definition(const IrInstruction *instruction){
    switch (instruction->op){
    case IR_CONST:
    case IR_MOV:
    case IR_LOAD:
    case IR_UNARY:
    case IR_BINARY:
    case IR_CALL:
    case IR_CAST:
    case IR_TRUNC32:
    case IR_ADDR:
    case IR_LOAD_MEM:
    case IR_TRUNC:
    case IR_FUNC_ADDR:
    case IR_INDIRECT_CALL:
    case IR_STR_ADDR:
        return instruction->destination;
    default:
        return -1;
    }
}
static IrInterpreterStatus collect_temps(const IrFunction *function, int **ids_out, size_t *count_out){
    int *ids = NULL;
    size_t count = 0;
    size_t capacity = 0;
    IrInterpreterStatus status = IR_INTERPRETER_OK;
    for (size_t i = 0; i < function->instruction_count && status == IR_INTERPRETER_OK; i++){
        const IrInstruction *instruction = &function->instructions[i];
        int definition = instruction_definition(instruction);
        if (definition >= 0)
            status = push_temp(&ids, &count, &capacity, definition);
        switch (instruction->op){
        case IR_MOV:
        case IR_STORE:
        case IR_DECLARE:
        case IR_UNARY:
        case IR_BRANCH:
        case IR_RETURN:
        case IR_CAST:
        case IR_TRUNC32:
        case IR_LOAD_MEM:
        case IR_TRUNC:
            if (status == IR_INTERPRETER_OK)
                status = push_temp(&ids, &count, &capacity, instruction->source1);
            break;
        case IR_BINARY:
            if (status == IR_INTERPRETER_OK)
                status = push_temp(&ids, &count, &capacity, instruction->source1);
            if (status == IR_INTERPRETER_OK)
                status = push_temp(&ids, &count, &capacity, instruction->source2);
            break;
        case IR_CALL:
            for (size_t a = 0; a < instruction->argument_count && status == IR_INTERPRETER_OK; a++)
                status = push_temp(&ids, &count, &capacity, instruction->arguments[a]);
            break;
        case IR_INDIRECT_CALL:
            if (status == IR_INTERPRETER_OK)
                status = push_temp(&ids, &count, &capacity, instruction->source1);
            for (size_t a = 0; a < instruction->argument_count && status == IR_INTERPRETER_OK; a++)
                status = push_temp(&ids, &count, &capacity, instruction->arguments[a]);
            break;
        default:
            break;
        }
    }
    if (status != IR_INTERPRETER_OK){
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
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus build_labels(const IrFunction *function, LabelEntry **labels_out, size_t *count_out){
    size_t count = 0;
    for (size_t i = 0; i < function->instruction_count; i++){
        if (function->instructions[i].op == IR_LABEL)
            count++;
    }
    *labels_out = NULL;
    *count_out = count;
    if (!count)
        return IR_INTERPRETER_OK;
    if (count > SIZE_MAX / sizeof(LabelEntry))
        return IR_INTERPRETER_OUT_OF_MEMORY;
    LabelEntry *labels = malloc(count * sizeof(*labels));
    if (!labels)
        return IR_INTERPRETER_OUT_OF_MEMORY;
    size_t next = 0;
    for (size_t i = 0; i < function->instruction_count; i++){
        if (function->instructions[i].op == IR_LABEL){
            labels[next].label = function->instructions[i].label;
            labels[next].index = i;
            next++;
        }
    }
    if (count > 1)
        qsort(labels, count, sizeof(*labels), compare_labels);
    *labels_out = labels;
    return IR_INTERPRETER_OK;
}
static int temp_column(const Frame *frame, int id){
    if (!frame->temp_count)
        return -1;
    const int *found = bsearch(&id, frame->temp_ids, frame->temp_count, sizeof(*frame->temp_ids), compare_ints);
    return found ? (int)(found - frame->temp_ids) : -1;
}
static int temp_is_int_get(const Frame *frame, int id){
    int column = temp_column(frame, id);
    return column >= 0 && frame->temp_is_int && frame->temp_is_int[column];
}
static int temp_kind_get(const Frame *frame, int id){
    int column = temp_column(frame, id);
    return column >= 0 && frame->temp_is_int ? frame->temp_is_int[column] : 0;
}
static void temp_set_bool(Frame *frame, int id, int value){
    int column = temp_column(frame, id);
    if (column >= 0){
        frame->itemps[column] = value ? 1 : 0;
        frame->temps[column] = value ? 1.0 : 0.0;
        if (frame->temp_is_int)
            frame->temp_is_int[column] = 2;
    }
}
static double temp_get(const Frame *frame, int id){
    int column = temp_column(frame, id);
    if (column < 0)
        return 0.0;
    if (frame->temp_is_int && frame->temp_is_int[column])
        return (double)frame->itemps[column];
    return frame->temps[column];
}
static int64_t temp_get_int(const Frame *frame, int id){
    int column = temp_column(frame, id);
    if (column < 0)
        return 0;
    if (frame->temp_is_int && frame->temp_is_int[column])
        return frame->itemps[column];
    return (int64_t)frame->temps[column];
}
static void temp_set(Frame *frame, int id, double value){
    int column = temp_column(frame, id);
    if (column >= 0){
        frame->temps[column] = value;
        if (frame->temp_is_int)
            frame->temp_is_int[column] = 0;
    }
}
static void temp_set_int(Frame *frame, int id, int64_t value){
    int column = temp_column(frame, id);
    if (column >= 0){
        frame->itemps[column] = value;
        frame->temps[column] = (double)value;
        if (frame->temp_is_int)
            frame->temp_is_int[column] = 1;
    }
}
static const LabelEntry *find_label(const Frame *frame, int label){
    LabelEntry key;
    key.label = label;
    key.index = 0;
    if (!frame->label_count)
        return NULL;
    return bsearch(&key, frame->labels, frame->label_count, sizeof(*frame->labels), compare_labels);
}
static IrInterpreterStatus collect_variable_ids(const IrFunction *function, int **ids_out, size_t *count_out){
    int *ids = NULL;
    size_t count = 0;
    size_t capacity = 0;
    IrInterpreterStatus status = IR_INTERPRETER_OK;
    for (size_t i = 0; i < function->parameter_count && status == IR_INTERPRETER_OK; i++)
        status = push_temp(&ids, &count, &capacity, function->parameter_ids[i]);
    for (size_t i = 0; i < function->capture_count && status == IR_INTERPRETER_OK; i++)
        status = push_temp(&ids, &count, &capacity, function->captures[i].local_id);
    for (size_t i = 0; i < function->instruction_count && status == IR_INTERPRETER_OK; i++){
        const IrInstruction *instruction = &function->instructions[i];
        if (instruction->op == IR_LOAD || instruction->op == IR_STORE || instruction->op == IR_DECLARE)
            status = push_temp(&ids, &count, &capacity, instruction->variable_id);
    }
    if (status != IR_INTERPRETER_OK){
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
    return IR_INTERPRETER_OK;
}
static int variable_column(const Frame *frame, int id){
    if (!frame->variable_count)
        return -1;
    const int *found = bsearch(&id, frame->variable_ids, frame->variable_count, sizeof(*frame->variable_ids), compare_ints);
    return found ? (int)(found - frame->variable_ids) : -1;
}
static void frame_write_var_bytes(Frame *owner, int column, int kind, double dvalue, int64_t ivalue){
    if (!owner->var_addresses || !owner->var_addresses[column] || !owner->ctx || !owner->ctx->memory)
        return;
    size_t address = owner->var_addresses[column];
    if (kind == 0)
        memcpy(owner->ctx->memory + address, &dvalue, sizeof(dvalue));
    else
        memcpy(owner->ctx->memory + address, &ivalue, sizeof(ivalue));
}
static int frame_read_var_bytes(Frame *owner, int column, int kind, double *dvalue, int64_t *ivalue){
    if (!owner->var_addresses || !owner->var_addresses[column] || !owner->ctx || !owner->ctx->memory)
        return 0;
    size_t address = owner->var_addresses[column];
    if (address + 8 > owner->ctx->memory_used)
        return 0;
    if (kind == 0)
        memcpy(dvalue, owner->ctx->memory + address, sizeof(*dvalue));
    else
        memcpy(ivalue, owner->ctx->memory + address, sizeof(*ivalue));
    return 1;
}
static IrInterpreterStatus variable_define(Frame *frame, int id, double value){
    int column = variable_column(frame, id);
    if (column < 0)
        return IR_INTERPRETER_INVALID_IR;
    frame->variable_values[column] = value;
    if (frame->variable_is_int)
        frame->variable_is_int[column] = 0;
    frame->variable_defined[column] = 1;
    frame_write_var_bytes(frame, column, 0, value, 0);
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus variable_define_int(Frame *frame, int id, int64_t value){
    int column = variable_column(frame, id);
    if (column < 0)
        return IR_INTERPRETER_INVALID_IR;
    frame->variable_ivars[column] = value;
    frame->variable_values[column] = (double)value;
    if (frame->variable_is_int)
        frame->variable_is_int[column] = 1;
    frame->variable_defined[column] = 1;
    frame_write_var_bytes(frame, column, 1, 0.0, value);
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus variable_define_bool(Frame *frame, int id, int value){
    int column = variable_column(frame, id);
    if (column < 0)
        return IR_INTERPRETER_INVALID_IR;
    frame->variable_ivars[column] = value ? 1 : 0;
    frame->variable_values[column] = value ? 1.0 : 0.0;
    if (frame->variable_is_int)
        frame->variable_is_int[column] = 2;
    frame->variable_defined[column] = 1;
    frame_write_var_bytes(frame, column, 2, 0.0, frame->variable_ivars[column]);
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus resolve_variable_slot(Frame *frame, int id, Frame **owner_out, int *column_out){
    for (size_t i = 0; i < frame->function->capture_count; i++){
        const IrCapture *capture = &frame->function->captures[i];
        if (capture->local_id != id)
            continue;
        for (Frame *ancestor = frame->parent_frame; ancestor; ancestor = ancestor->parent_frame){
            if (ancestor->function->id == capture->function_id)
                return resolve_variable_slot(ancestor, capture->variable_id, owner_out, column_out);
        }
        return IR_INTERPRETER_UNDEFINED_VARIABLE;
    }
    int column = variable_column(frame, id);
    if (column < 0)
        return IR_INTERPRETER_INVALID_IR;
    *owner_out = frame;
    *column_out = column;
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus variable_assign(Frame *frame, int id, double value){
    Frame *owner = NULL;
    int column = -1;
    IrInterpreterStatus status = resolve_variable_slot(frame, id, &owner, &column);
    if (status != IR_INTERPRETER_OK)
        return status;
    if (!owner->variable_defined[column])
        return IR_INTERPRETER_UNDEFINED_VARIABLE;
    owner->variable_values[column] = value;
    frame_write_var_bytes(owner, column, 0, value, 0);
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus variable_load(Frame *frame, int id, double *value){
    Frame *owner = NULL;
    int column = -1;
    IrInterpreterStatus status = resolve_variable_slot(frame, id, &owner, &column);
    if (status != IR_INTERPRETER_OK)
        return status;
    if (!owner->variable_defined[column])
        return IR_INTERPRETER_UNDEFINED_VARIABLE;
    {
        double stored = owner->variable_values[column];
        if (frame_read_var_bytes(owner, column, 0, &stored, NULL))
            owner->variable_values[column] = stored;
    }
    *value = owner->variable_values[column];
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus variable_assign_int(Frame *frame, int id, int64_t value){
    Frame *owner = NULL;
    int column = -1;
    IrInterpreterStatus status = resolve_variable_slot(frame, id, &owner, &column);
    if (status != IR_INTERPRETER_OK)
        return status;
    if (!owner->variable_defined[column])
        return IR_INTERPRETER_UNDEFINED_VARIABLE;
    owner->variable_ivars[column] = value;
    owner->variable_values[column] = (double)value;
    if (owner->variable_is_int)
        owner->variable_is_int[column] = 1;
    frame_write_var_bytes(owner, column, 1, 0.0, value);
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus variable_load_int(Frame *frame, int id, int64_t *value){
    Frame *owner = NULL;
    int column = -1;
    IrInterpreterStatus status = resolve_variable_slot(frame, id, &owner, &column);
    if (status != IR_INTERPRETER_OK)
        return status;
    if (!owner->variable_defined[column])
        return IR_INTERPRETER_UNDEFINED_VARIABLE;
    {
        int64_t stored = owner->variable_ivars[column];
        if (frame_read_var_bytes(owner, column, 1, NULL, &stored))
            owner->variable_ivars[column] = stored;
    }
    *value = owner->variable_is_int && owner->variable_is_int[column]
        ? owner->variable_ivars[column] : (int64_t)owner->variable_values[column];
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus variable_assign_bool(Frame *frame, int id, int value){
    Frame *owner = NULL;
    int column = -1;
    IrInterpreterStatus status = resolve_variable_slot(frame, id, &owner, &column);
    if (status != IR_INTERPRETER_OK)
        return status;
    if (!owner->variable_defined[column])
        return IR_INTERPRETER_UNDEFINED_VARIABLE;
    owner->variable_ivars[column] = value ? 1 : 0;
    owner->variable_values[column] = value ? 1.0 : 0.0;
    if (owner->variable_is_int)
        owner->variable_is_int[column] = 2;
    frame_write_var_bytes(owner, column, 2, 0.0, owner->variable_ivars[column]);
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus variable_load_bool(Frame *frame, int id, int *value){
    Frame *owner = NULL;
    int column = -1;
    IrInterpreterStatus status = resolve_variable_slot(frame, id, &owner, &column);
    if (status != IR_INTERPRETER_OK)
        return status;
    if (!owner->variable_defined[column])
        return IR_INTERPRETER_UNDEFINED_VARIABLE;
    int64_t stored = owner->variable_ivars[column];
    if (frame_read_var_bytes(owner, column, 2, NULL, &stored))
        owner->variable_ivars[column] = stored;
    else
        stored = owner->variable_is_int && owner->variable_is_int[column] != 0
            ? owner->variable_ivars[column] : (int64_t)owner->variable_values[column];
    *value = stored != 0;
    return IR_INTERPRETER_OK;
}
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
static void frame_free(Frame *frame){
    free(frame->temp_ids);
    free(frame->temps);
    free(frame->itemps);
    free(frame->temp_is_int);
    free(frame->variable_ivars);
    free(frame->variable_is_int);
    free(frame->var_addresses);
    free(frame->labels);
    free(frame->variable_ids);
    free(frame->variable_values);
    free(frame->variable_defined);
}
static IrInterpreterStatus apply_unary(UnaryOp op, double value, double *result){
    switch (op){
    case UNARY_POSITIVE:
        *result = value;
        return IR_INTERPRETER_OK;
    case UNARY_NEGATIVE:
        *result = -value;
        return IR_INTERPRETER_OK;
    case UNARY_NOT:
        *result = value == 0.0 ? 1.0 : 0.0;
        return IR_INTERPRETER_OK;
    case UNARY_DEREF:
    case UNARY_ADDR:
        return IR_INTERPRETER_INVALID_IR;
    }
    return IR_INTERPRETER_INVALID_IR;
}
static IrInterpreterStatus apply_binary(BinaryOp op, double left, double right, double *result){
    double value = 0.0;
    switch (op){
    case BINARY_ADD: value = left + right; break;
    case BINARY_SUB: value = left - right; break;
    case BINARY_MUL: value = left * right; break;
    case BINARY_DIV:
        if (right == 0.0)
            return IR_INTERPRETER_RUNTIME_ERROR;
        value = left / right;
        break;
    case BINARY_POW:
        errno = 0;
        value = pow(left, right);
        if (errno == EDOM || errno == ERANGE)
            return IR_INTERPRETER_RUNTIME_ERROR;
        break;
    case BINARY_EQ: value = left == right ? 1.0 : 0.0; break;
    case BINARY_NE: value = left != right ? 1.0 : 0.0; break;
    case BINARY_LT: value = left < right ? 1.0 : 0.0; break;
    case BINARY_LE: value = left <= right ? 1.0 : 0.0; break;
    case BINARY_GT: value = left > right ? 1.0 : 0.0; break;
    case BINARY_GE: value = left >= right ? 1.0 : 0.0; break;
    case BINARY_AND: value = left != 0.0 && right != 0.0 ? 1.0 : 0.0; break;
    case BINARY_OR: value = left != 0.0 || right != 0.0 ? 1.0 : 0.0; break;
    default:
        return IR_INTERPRETER_INVALID_IR;
    }
    if (!isfinite(value))
        return IR_INTERPRETER_RUNTIME_ERROR;
    *result = value;
    return IR_INTERPRETER_OK;
}
static IrInterpreterStatus apply_binary_int(BinaryOp op, int64_t left, int64_t right, int64_t *result){
    switch (op){
    case BINARY_ADD: *result = (int64_t)((uint64_t)left + (uint64_t)right); return IR_INTERPRETER_OK;
    case BINARY_SUB: *result = (int64_t)((uint64_t)left - (uint64_t)right); return IR_INTERPRETER_OK;
    case BINARY_MUL: *result = (int64_t)((uint64_t)left * (uint64_t)right); return IR_INTERPRETER_OK;
    case BINARY_DIV:
        if (right == 0 || (left == INT64_MIN && right == -1))
            return IR_INTERPRETER_RUNTIME_ERROR;
        *result = left / right;
        return IR_INTERPRETER_OK;
    case BINARY_MOD:
        if (right == 0)
            return IR_INTERPRETER_RUNTIME_ERROR;
        *result = right == -1 ? 0 : left % right;
        return IR_INTERPRETER_OK;
    default:
        return IR_INTERPRETER_INVALID_IR;
    }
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
static int try_builtin(const char *name, const double *arguments, size_t argument_count, double *result, IrInterpreterStatus *status){
    if (strcmp(name, "panic") == 0){
        if (argument_count != 1){
            *status = IR_INTERPRETER_INVALID_ARGUMENT_COUNT;
            return 1;
        }
        if (arguments[0] == 0.0){
            *status = IR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        *result = arguments[0];
        *status = IR_INTERPRETER_OK;
        return 1;
    }
    if (strcmp(name, "input") == 0){
        if (argument_count != 0){
            *status = IR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        char buffer[256];
        if (!fgets(buffer, sizeof(buffer), stdin)){
            *status = IR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        char *end = NULL;
        double value = strtod(buffer, &end);
        if (end == buffer || !isfinite(value)){
            *status = IR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        *result = value;
        *status = IR_INTERPRETER_OK;
        return 1;
    }
    if (strcmp(name, "print") == 0){
        if (argument_count != 1){
            *status = IR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        printf("%.17g\n", arguments[0]);
        fflush(stdout);
        *result = arguments[0];
        *status = IR_INTERPRETER_OK;
        return 1;
    }
    if (strcmp(name, "pow") == 0){
        if (argument_count != 2){
            *status = IR_INTERPRETER_INVALID_ARGUMENT_COUNT;
            return 1;
        }
        errno = 0;
        double value = pow(arguments[0], arguments[1]);
        if (errno == EDOM || errno == ERANGE || !isfinite(value)){
            *status = IR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        *result = value;
        *status = IR_INTERPRETER_OK;
        return 1;
    }
    for (size_t i = 0; i < sizeof(builtin_functions) / sizeof(builtin_functions[0]); i++){
        if (strcmp(name, builtin_functions[i].name) != 0)
            continue;
        if (argument_count != 1){
            *status = IR_INTERPRETER_INVALID_ARGUMENT_COUNT;
            return 1;
        }
        errno = 0;
        double value = builtin_functions[i].function(arguments[0]);
        if (errno == EDOM || errno == ERANGE || !isfinite(value)){
            *status = IR_INTERPRETER_RUNTIME_ERROR;
            return 1;
        }
        *result = value;
        *status = IR_INTERPRETER_OK;
        return 1;
    }
    return 0;
}
static const IrFunction *find_function(const IrModule *module, const char *name);
static int64_t truncate_value(int64_t value, int code){
    int width = code & 0xFF;
    int is_unsigned = (code >> 8) & 1;
    uint64_t bits = (uint64_t)value;
    uint64_t mask = width >= 64 ? ~0ULL : ((1ULL << width) - 1ULL);
    uint64_t low = bits & mask;
    if (is_unsigned)
        return (int64_t)low;
    if (width < 64 && (low & (1ULL << (width - 1))))
        low |= ~mask;
    return (int64_t)low;
}
static IrInterpreterStatus execute_function(ExecCtx *ctx, const IrFunction *function, size_t function_index, const double *arguments, const int64_t *iarguments, const unsigned char *arg_is_int, size_t argument_count, unsigned depth, double *result, int64_t *iresult, int *result_is_int);
static IrInterpreterStatus call_function(ExecCtx *ctx, int function_id, const char *name, const double *arguments, const int64_t *iarguments, const unsigned char *arg_is_int, size_t argument_count, unsigned depth, double *result, int64_t *iresult, int *result_is_int){
    if (function_id == -2){
        /* External C calls have no interpreter semantics. */
        return IR_INTERPRETER_RUNTIME_ERROR;
    }
    if (function_id < 0){
        IrInterpreterStatus builtin_status = IR_INTERPRETER_OK;
        if (try_builtin(name, arguments, argument_count, result, &builtin_status))
            return builtin_status;
        return IR_INTERPRETER_UNDEFINED_FUNCTION;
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
        return IR_INTERPRETER_UNDEFINED_FUNCTION;
    const IrFunction *function = &ctx->module->functions[function_index];
    if (argument_count != function->parameter_count)
        return IR_INTERPRETER_INVALID_ARGUMENT_COUNT;
    if (depth >= MAX_CALL_DEPTH)
        return IR_INTERPRETER_RECURSION_LIMIT;
    return execute_function(ctx, function, function_index, arguments, iarguments, arg_is_int, argument_count, depth + 1, result, iresult, result_is_int);
}
static IrInterpreterStatus execute_function(ExecCtx *ctx, const IrFunction *function, size_t function_index, const double *arguments, const int64_t *iarguments, const unsigned char *arg_is_int, size_t argument_count, unsigned depth, double *result, int64_t *iresult, int *result_is_int){
    Frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.function = function;
    frame.function_index = function_index;
    IrInterpreterStatus status = collect_temps(function, &frame.temp_ids, &frame.temp_count);
    if (status != IR_INTERPRETER_OK)
        return status;
    if (frame.temp_count){
        if (frame.temp_count > SIZE_MAX / sizeof(*frame.temps)){
            frame_free(&frame);
            return IR_INTERPRETER_OUT_OF_MEMORY;
        }
        frame.temps = calloc(frame.temp_count, sizeof(*frame.temps));
        frame.itemps = calloc(frame.temp_count, sizeof(*frame.itemps));
        frame.temp_is_int = calloc(frame.temp_count, sizeof(*frame.temp_is_int));
        if (!frame.temps || !frame.itemps || !frame.temp_is_int){
            frame_free(&frame);
            return IR_INTERPRETER_OUT_OF_MEMORY;
        }
    }
    status = build_labels(function, &frame.labels, &frame.label_count);
    if (status != IR_INTERPRETER_OK){
        frame_free(&frame);
        return status;
    }
    status = collect_variable_ids(function, &frame.variable_ids, &frame.variable_count);
    if (status != IR_INTERPRETER_OK){
        frame_free(&frame);
        return status;
    }
    if (frame.variable_count){
        if (frame.variable_count > SIZE_MAX / sizeof(*frame.variable_values)){
            frame_free(&frame);
            return IR_INTERPRETER_OUT_OF_MEMORY;
        }
        frame.variable_values = calloc(frame.variable_count, sizeof(*frame.variable_values));
        frame.variable_ivars = calloc(frame.variable_count, sizeof(*frame.variable_ivars));
        frame.variable_is_int = calloc(frame.variable_count, sizeof(*frame.variable_is_int));
        frame.variable_defined = calloc(frame.variable_count, sizeof(*frame.variable_defined));
        if (!frame.variable_values || !frame.variable_ivars || !frame.variable_is_int || !frame.variable_defined){
            frame_free(&frame);
            return IR_INTERPRETER_OUT_OF_MEMORY;
        }
    }
    frame.ctx = ctx;
    frame.memory_base = ctx->memory_used;
    if (frame.variable_count){
        frame.var_addresses = calloc(frame.variable_count, sizeof(*frame.var_addresses));
        if (!frame.var_addresses){
            frame_free(&frame);
            return IR_INTERPRETER_OUT_OF_MEMORY;
        }
        for (size_t vi = 0; vi < frame.variable_count && status == IR_INTERPRETER_OK; vi++){
            size_t elements = 1;
            for (size_t ii = 0; ii < function->instruction_count; ii++){
                const IrInstruction *candidate = &function->instructions[ii];
                if (candidate->op == IR_DECLARE && candidate->variable_id == frame.variable_ids[vi] && candidate->array_length > elements)
                    elements = candidate->array_length;
            }
            for (size_t pi = 0; pi < function->parameter_count; pi++){
                if (function->parameter_ids && function->parameter_ids[pi] == frame.variable_ids[vi] &&
                    function->parameter_sizes && function->parameter_sizes[pi]){
                    size_t units = (function->parameter_sizes[pi] + 7) / 8;
                    if (units > elements)
                        elements = units;
                }
            }
            frame.var_addresses[vi] = ctx_mem_alloc(ctx, elements * 8);
            if (!frame.var_addresses[vi])
                status = IR_INTERPRETER_OUT_OF_MEMORY;
        }
        if (status != IR_INTERPRETER_OK){
            ctx->memory_used = frame.memory_base;
            frame_free(&frame);
            return status;
        }
    }
    for (size_t i = 0; i < argument_count && status == IR_INTERPRETER_OK; i++){
        if (arg_is_int && arg_is_int[i] == 2 && iarguments)
            status = variable_define_bool(&frame, function->parameter_ids[i], iarguments[i] != 0);
        else if (arg_is_int && arg_is_int[i] == 1 && iarguments)
            status = variable_define_int(&frame, function->parameter_ids[i], iarguments[i]);
        else
            status = variable_define(&frame, function->parameter_ids[i], arguments[i]);
    }
    if (status == IR_INTERPRETER_OK){
        frame.parent_frame = ctx->top;
        ctx->top = &frame;
    }
    size_t pc = 0;
    int returned = 0;
    while (status == IR_INTERPRETER_OK && pc < function->instruction_count){
        if (++ctx->steps > MAX_STEPS){
            status = IR_INTERPRETER_LOOP_LIMIT;
            break;
        }
        const IrInstruction *instruction = &function->instructions[pc];
        if (ctx->diag){
            ctx->diag->function_index = frame.function_index;
            ctx->diag->instruction_index = pc;
            ctx->diag->line = instruction->line;
            ctx->diag->column = instruction->column;
        }
        switch (instruction->op){
        case IR_ADDR: {
            Frame *owner = NULL;
            int column = -1;
            status = resolve_variable_slot(&frame, instruction->variable_id, &owner, &column);
            if (status == IR_INTERPRETER_OK)
                temp_set_int(&frame, instruction->destination, (int64_t)owner->var_addresses[column]);
            pc++;
            break;
        }
        case IR_LOAD_MEM: {
            int64_t address_value = temp_get_int(&frame, instruction->source1);
            if (instruction->is_int && instruction->int_value >= 1 && instruction->int_value <= 2){
                if (address_value <= 0 || (size_t)address_value + 1 > ctx->memory_used)
                    status = IR_INTERPRETER_RUNTIME_ERROR;
                else
                    temp_set_int(&frame, instruction->destination, instruction->int_value == 1
                        ? (int64_t)(int8_t)ctx->memory[(size_t)address_value]
                        : (int64_t)ctx->memory[(size_t)address_value]);
            } else if (address_value <= 0 || (size_t)address_value + 8 > ctx->memory_used){
                status = IR_INTERPRETER_RUNTIME_ERROR;
            } else if (instruction->is_bool){
                int64_t stored = 0;
                memcpy(&stored, ctx->memory + (size_t)address_value, sizeof(stored));
                temp_set_bool(&frame, instruction->destination, stored != 0);
            } else if (instruction->is_int){
                int64_t stored = 0;
                memcpy(&stored, ctx->memory + (size_t)address_value, sizeof(stored));
                temp_set_int(&frame, instruction->destination, stored);
            } else {
                double stored = 0.0;
                memcpy(&stored, ctx->memory + (size_t)address_value, sizeof(stored));
                temp_set(&frame, instruction->destination, stored);
            }
            pc++;
            break;
        }
        case IR_STR_ADDR: {
            if (instruction->int_value < 0 || (size_t)instruction->int_value >= ctx->module->string_count || !ctx->string_addresses)
                status = IR_INTERPRETER_RUNTIME_ERROR;
            else
                temp_set_int(&frame, instruction->destination, (int64_t)ctx->string_addresses[instruction->int_value]);
            pc++;
            break;
        }
        case IR_STORE_MEM: {
            int64_t address_value = temp_get_int(&frame, instruction->source2);
            if (instruction->is_int && instruction->int_value >= 1 && instruction->int_value <= 2){
                if (address_value <= 0 || (size_t)address_value + 1 > ctx->memory_used)
                    status = IR_INTERPRETER_RUNTIME_ERROR;
                else
                    ctx->memory[(size_t)address_value] = (unsigned char)temp_get_int(&frame, instruction->source1);
            } else if (address_value <= 0 || (size_t)address_value + 8 > ctx->memory_used){
                status = IR_INTERPRETER_RUNTIME_ERROR;
            } else if (instruction->is_bool){
                int64_t stored = temp_get_int(&frame, instruction->source1) ? 1 : 0;
                memcpy(ctx->memory + (size_t)address_value, &stored, sizeof(stored));
            } else if (instruction->is_int){
                int64_t stored = temp_get_int(&frame, instruction->source1);
                memcpy(ctx->memory + (size_t)address_value, &stored, sizeof(stored));
            } else {
                double stored = temp_get(&frame, instruction->source1);
                memcpy(ctx->memory + (size_t)address_value, &stored, sizeof(stored));
            }
            pc++;
            break;
        }
        case IR_CONST:
            if (instruction->is_bool)
                temp_set_bool(&frame, instruction->destination, instruction->int_value != 0);
            else if (instruction->is_int)
                temp_set_int(&frame, instruction->destination, instruction->int_value);
            else
                temp_set(&frame, instruction->destination, instruction->constant_value);
            pc++;
            break;
        case IR_TRUNC: {
            int64_t value = temp_get_int(&frame, instruction->source1);
            int64_t truncated = truncate_value(value, (int)instruction->int_value);
            temp_set_int(&frame, instruction->destination, truncated);
            pc++;
            break;
        }
        case IR_TRUNC32: {
            int64_t value = temp_get_int(&frame, instruction->source1);
            uint32_t bits = (uint32_t)value;
            int64_t truncated = bits <= 2147483647u ? (int64_t)bits : (int64_t)bits - 4294967296LL;
            temp_set_int(&frame, instruction->destination, truncated);
            pc++;
            break;
        }
        case IR_CAST:
            if (instruction->is_bool)
                temp_set_bool(&frame, instruction->destination,
                              temp_kind_get(&frame, instruction->source1) == 0
                                  ? temp_get(&frame, instruction->source1) != 0.0
                                  : temp_get_int(&frame, instruction->source1) != 0);
            else if (instruction->is_int)
                temp_set_int(&frame, instruction->destination, temp_get_int(&frame, instruction->source1));
            else
                temp_set(&frame, instruction->destination, temp_get(&frame, instruction->source1));
            pc++;
            break;
        case IR_MOV:
            if (temp_kind_get(&frame, instruction->source1) == 2)
                temp_set_bool(&frame, instruction->destination, temp_get_int(&frame, instruction->source1) != 0);
            else if (temp_kind_get(&frame, instruction->source1) == 1)
                temp_set_int(&frame, instruction->destination, temp_get_int(&frame, instruction->source1));
            else
                temp_set(&frame, instruction->destination, temp_get(&frame, instruction->source1));
            pc++;
            break;
        case IR_LOAD: {
            if (instruction->is_bool){
                int value = 0;
                status = variable_load_bool(&frame, instruction->variable_id, &value);
                if (status == IR_INTERPRETER_OK)
                    temp_set_bool(&frame, instruction->destination, value);
            } else if (instruction->is_int){
                int64_t value = 0;
                status = variable_load_int(&frame, instruction->variable_id, &value);
                if (status == IR_INTERPRETER_OK)
                    temp_set_int(&frame, instruction->destination, value);
            } else {
                double value = 0.0;
                status = variable_load(&frame, instruction->variable_id, &value);
                if (status == IR_INTERPRETER_OK)
                    temp_set(&frame, instruction->destination, value);
            }
            pc++;
            break;
        }
        case IR_STORE:
            if (instruction->is_bool)
                status = variable_assign_bool(&frame, instruction->variable_id, temp_get_int(&frame, instruction->source1) != 0);
            else if (instruction->is_int)
                status = variable_assign_int(&frame, instruction->variable_id, temp_get_int(&frame, instruction->source1));
            else
                status = variable_assign(&frame, instruction->variable_id, temp_get(&frame, instruction->source1));
            pc++;
            break;
        case IR_DECLARE:
            if (instruction->is_bool)
                status = variable_define_bool(&frame, instruction->variable_id, temp_get_int(&frame, instruction->source1) != 0);
            else if (instruction->is_int)
                status = variable_define_int(&frame, instruction->variable_id, temp_get_int(&frame, instruction->source1));
            else
                status = variable_define(&frame, instruction->variable_id, temp_get(&frame, instruction->source1));
            pc++;
            break;
        case IR_LABEL:
            pc++;
            break;
        case IR_JUMP: {
            const LabelEntry *target = find_label(&frame, instruction->label);
            if (!target){
                status = IR_INTERPRETER_INVALID_IR;
                break;
            }
            pc = target->index;
            break;
        }
        case IR_BRANCH: {
            const LabelEntry *target = find_label(&frame, instruction->label);
            if (!target){
                status = IR_INTERPRETER_INVALID_IR;
                break;
            }
            pc = temp_get(&frame, instruction->source1) != 0.0 ? target->index : pc + 1;
            break;
        }
        case IR_UNARY: {
            if (instruction->op == IR_UNARY && instruction->unary_op == UNARY_NEGATIVE && instruction->is_int){
                int64_t operand = temp_get_int(&frame, instruction->source1);
                temp_set_int(&frame, instruction->destination, (int64_t)(0ULL - (uint64_t)operand));
            } else if (instruction->is_bool){
                double value = 0.0;
                status = apply_unary(instruction->unary_op, temp_get(&frame, instruction->source1), &value);
                if (status == IR_INTERPRETER_OK)
                    temp_set_bool(&frame, instruction->destination, value != 0.0);
            } else {
                double value = 0.0;
                status = apply_unary(instruction->unary_op, temp_get(&frame, instruction->source1), &value);
                if (status == IR_INTERPRETER_OK)
                    temp_set(&frame, instruction->destination, value);
            }
            pc++;
            break;
        }
        case IR_BINARY: {
            if (instruction->is_int){
                int64_t value = 0;
                status = apply_binary_int(instruction->binary_op, temp_get_int(&frame, instruction->source1), temp_get_int(&frame, instruction->source2), &value);
                if (status == IR_INTERPRETER_OK)
                    temp_set_int(&frame, instruction->destination, value);
            } else if (instruction->is_bool &&
                       (instruction->binary_op == BINARY_AND || instruction->binary_op == BINARY_OR)){
                double left = temp_get(&frame, instruction->source1);
                double right = temp_get(&frame, instruction->source2);
                int value = instruction->binary_op == BINARY_AND ? (left != 0.0 && right != 0.0) : (left != 0.0 || right != 0.0);
                temp_set_bool(&frame, instruction->destination, value);
            } else if (temp_is_int_get(&frame, instruction->source1) && temp_is_int_get(&frame, instruction->source2) &&
                       instruction->binary_op != BINARY_AND && instruction->binary_op != BINARY_OR &&
                       instruction->binary_op != BINARY_POW){
                int64_t left = temp_get_int(&frame, instruction->source1);
                int64_t right = temp_get_int(&frame, instruction->source2);
                int value = 0;
                switch (instruction->binary_op){
                case BINARY_EQ: value = left == right; break;
                case BINARY_NE: value = left != right; break;
                case BINARY_LT: value = left < right; break;
                case BINARY_LE: value = left <= right; break;
                case BINARY_GT: value = left > right; break;
                case BINARY_GE: value = left >= right; break;
                default: value = 0; break;
                }
                temp_set(&frame, instruction->destination, value ? 1.0 : 0.0);
            } else {
                double value = 0.0;
                status = apply_binary(instruction->binary_op, temp_get(&frame, instruction->source1), temp_get(&frame, instruction->source2), &value);
                if (status == IR_INTERPRETER_OK)
                    temp_set(&frame, instruction->destination, value);
            }
            pc++;
            break;
        }
        case IR_FUNC_ADDR: {
            temp_set_int(&frame, instruction->destination, instruction->int_value);
            pc++;
            break;
        }
        case IR_INDIRECT_CALL:
        case IR_CALL: {
            double *values = NULL;
            int64_t *ivalue_args = NULL;
            unsigned char *arg_kinds = NULL;
            if (instruction->argument_count){
                if (instruction->argument_count > SIZE_MAX / sizeof(*values)){
                    status = IR_INTERPRETER_OUT_OF_MEMORY;
                    break;
                }
                values = malloc(instruction->argument_count * sizeof(*values));
                ivalue_args = malloc(instruction->argument_count * sizeof(*ivalue_args));
                arg_kinds = malloc(instruction->argument_count * sizeof(*arg_kinds));
                if (!values || !ivalue_args || !arg_kinds){
                    free(values);
                    free(ivalue_args);
                    free(arg_kinds);
                    status = IR_INTERPRETER_OUT_OF_MEMORY;
                    break;
                }
                for (size_t a = 0; a < instruction->argument_count; a++){
                    values[a] = temp_get(&frame, instruction->arguments[a]);
                    ivalue_args[a] = temp_get_int(&frame, instruction->arguments[a]);
                    arg_kinds[a] = (unsigned char)temp_kind_get(&frame, instruction->arguments[a]);
                }
            }
            double value = 0.0;
            int64_t ivalue = 0;
            int value_is_int = 0;
            if (instruction->op == IR_INDIRECT_CALL){
                int64_t fp_value = temp_get_int(&frame, instruction->source1);
                if (fp_value <= 0)
                    status = IR_INTERPRETER_RUNTIME_ERROR;
                else
                    status = call_function(ctx, (int)(fp_value - 1), instruction->name, values, ivalue_args, arg_kinds, instruction->argument_count, depth, &value, &ivalue, &value_is_int);
            } else if (instruction->function_id == -1 && instruction->name &&
                       (strcmp(instruction->name, "alloc") == 0 || strcmp(instruction->name, "free") == 0)){
                if (instruction->argument_count != 1){
                    status = IR_INTERPRETER_INVALID_ARGUMENT_COUNT;
                } else if (strcmp(instruction->name, "free") == 0){
                    value_is_int = 1;
                } else {
                    int64_t size = ivalue_args[0];
                    if (size <= 0){
                        value_is_int = 1;
                        ivalue = 0;
                    } else {
                        size_t address = ctx_mem_alloc(ctx, (size_t)size);
                        if (!address)
                            status = IR_INTERPRETER_OUT_OF_MEMORY;
                        else {
                            memset(ctx->memory + address, 0, (size_t)size);
                            value_is_int = 1;
                            ivalue = (int64_t)address;
                        }
                    }
                }
            } else {
                status = call_function(ctx, instruction->function_id, instruction->name, values, ivalue_args, arg_kinds, instruction->argument_count, depth, &value, &ivalue, &value_is_int);
            }
            free(values);
            free(ivalue_args);
            free(arg_kinds);
            if (status == IR_INTERPRETER_OK){
                if (value_is_int == 2)
                    temp_set_bool(&frame, instruction->destination, ivalue != 0);
                else if (value_is_int == 1)
                    temp_set_int(&frame, instruction->destination, ivalue);
                else
                    temp_set(&frame, instruction->destination, value);
            }
            pc++;
            break;
        }
        case IR_RETURN:
            *result = temp_get(&frame, instruction->source1);
            if (iresult)
                *iresult = temp_get_int(&frame, instruction->source1);
            if (result_is_int)
                *result_is_int = instruction->is_bool ? 2 : instruction->is_int ? 1 : 0;
            returned = 1;
            pc = function->instruction_count;
            break;
        default:
            status = IR_INTERPRETER_RUNTIME_ERROR;
            break;
        }
    }
    if (status == IR_INTERPRETER_OK && !returned)
        status = IR_INTERPRETER_INVALID_IR;
    if (ctx->top == &frame)
        ctx->top = frame.parent_frame;
    ctx->memory_used = frame.memory_base;
    frame_free(&frame);
    return status;
}
static const IrFunction *find_function(const IrModule *module, const char *name){
    for (size_t i = 0; i < module->function_count; i++){
        if (strcmp(module->functions[i].name, name) == 0)
            return &module->functions[i];
    }
    return NULL;
}
IrInterpreterStatus ir_interpret_diag(const IrModule *module, double *result, IrInterpreterDiagnostic *diagnostic){
    if (diagnostic){
        memset(diagnostic, 0, sizeof(*diagnostic));
        diagnostic->function_index = SIZE_MAX;
        diagnostic->instruction_index = SIZE_MAX;
    }
    if (!result){
        if (diagnostic)
            diagnostic->status = IR_INTERPRETER_INVALID_MODULE;
        return IR_INTERPRETER_INVALID_MODULE;
    }
    *result = 0.0;
    if (!module){
        if (diagnostic)
            diagnostic->status = IR_INTERPRETER_INVALID_MODULE;
        return IR_INTERPRETER_INVALID_MODULE;
    }
    IrValidateDiagnostic validation;
    IrValidateStatus validated = ir_validate_diag(module, diagnostic ? &validation : NULL);
    if (validated == IR_VALID_OUT_OF_MEMORY){
        if (diagnostic)
            diagnostic->status = IR_INTERPRETER_OUT_OF_MEMORY;
        return IR_INTERPRETER_OUT_OF_MEMORY;
    }
    if (validated != IR_VALID_OK){
        if (diagnostic){
            diagnostic->status = IR_INTERPRETER_INVALID_IR;
            diagnostic->function_index = validation.function_index;
            diagnostic->instruction_index = validation.instruction_index;
            diagnostic->line = validation.line;
            diagnostic->column = validation.column;
        }
        return IR_INTERPRETER_INVALID_IR;
    }
    const IrFunction *main_function = find_function(module, "main");
    if (!main_function){
        if (diagnostic)
            diagnostic->status = IR_INTERPRETER_UNDEFINED_FUNCTION;
        return IR_INTERPRETER_UNDEFINED_FUNCTION;
    }
    size_t main_index = 0;
    for (size_t i = 0; i < module->function_count; i++){
        if (&module->functions[i] == main_function)
            main_index = i;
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
            diagnostic->status = IR_INTERPRETER_OUT_OF_MEMORY;
        return IR_INTERPRETER_OUT_OF_MEMORY;
    }
    if (module->string_count){
        ctx.string_addresses = calloc(module->string_count, sizeof(*ctx.string_addresses));
        if (!ctx.string_addresses){
            free(ctx.memory);
            if (diagnostic)
                diagnostic->status = IR_INTERPRETER_OUT_OF_MEMORY;
            return IR_INTERPRETER_OUT_OF_MEMORY;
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
    IrInterpreterStatus status = execute_function(&ctx, main_function, main_index, NULL, NULL, NULL, 0, 0, result, NULL, NULL);
    free(ctx.string_addresses);
    free(ctx.memory);
    if (diagnostic && diagnostic->status == IR_INTERPRETER_OK)
        diagnostic->status = status;
    return status;
}
IrInterpreterStatus ir_interpret(const IrModule *module, double *result){
    return ir_interpret_diag(module, result, NULL);
}
const char *ir_interpreter_status_string(IrInterpreterStatus status){
    switch (status){
    case IR_INTERPRETER_OK: return "ok";
    case IR_INTERPRETER_INVALID_MODULE: return "invalid module";
    case IR_INTERPRETER_INVALID_IR: return "invalid IR";
    case IR_INTERPRETER_UNDEFINED_VARIABLE: return "undefined variable";
    case IR_INTERPRETER_UNDEFINED_FUNCTION: return "undefined function";
    case IR_INTERPRETER_INVALID_ARGUMENT_COUNT: return "invalid argument count";
    case IR_INTERPRETER_RUNTIME_ERROR: return "runtime error";
    case IR_INTERPRETER_LOOP_LIMIT: return "loop limit exceeded";
    case IR_INTERPRETER_RECURSION_LIMIT: return "recursion limit exceeded";
    case IR_INTERPRETER_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
