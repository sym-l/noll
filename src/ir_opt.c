/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <string.h>
#include "ir_opt.h"
#include "ir_validate.h"
static char *copy_string(const char *text){
    if (!text)
        return NULL;
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, text, length + 1);
    return copy;
}
static IrInstruction *clone_instruction(const IrInstruction *instruction){
    IrInstruction *copy = malloc(sizeof(*copy));
    if (!copy)
        return NULL;
    *copy = *instruction;
    copy->name = NULL;
    copy->arguments = NULL;
    copy->argument_sizes = NULL;
    copy->argument_classes = NULL;
    if (instruction->name){
        copy->name = copy_string(instruction->name);
        if (!copy->name){
            free(copy);
            return NULL;
        }
    }
    if (instruction->argument_count){
        copy->arguments = malloc(instruction->argument_count * sizeof(*copy->arguments));
        if (!copy->arguments){
            free(copy->name);
            free(copy);
            return NULL;
        }
        memcpy(copy->arguments, instruction->arguments, instruction->argument_count * sizeof(*copy->arguments));
    }
    if (instruction->argument_sizes){
        copy->argument_sizes = malloc(instruction->argument_count * sizeof(*copy->argument_sizes));
        if (!copy->argument_sizes){
            free(copy->name);
            free(copy->arguments);
            free(copy);
            return NULL;
        }
        memcpy(copy->argument_sizes, instruction->argument_sizes, instruction->argument_count * sizeof(*copy->argument_sizes));
    }
    if (instruction->argument_classes){
        copy->argument_classes = malloc(instruction->argument_count * 2 * sizeof(*copy->argument_classes));
        if (!copy->argument_classes){
            free(copy->name);
            free(copy->arguments);
            free(copy->argument_sizes);
            free(copy);
            return NULL;
        }
        memcpy(copy->argument_classes, instruction->argument_classes, instruction->argument_count * 2 * sizeof(*copy->argument_classes));
    }
    return copy;
}
static void free_function_contents(IrFunction *function){
    free(function->name);
    if (function->parameters){
        for (size_t i = 0; i < function->parameter_count; i++)
            free(function->parameters[i]);
        free(function->parameters);
    }
    free(function->parameter_ids);
    free(function->parameter_sizes);
    free(function->parameter_kinds);
    free(function->captures);
    for (size_t i = 0; i < function->instruction_count; i++){
        free(function->instructions[i].name);
        free(function->instructions[i].arguments);
        free(function->instructions[i].argument_sizes);
        free(function->instructions[i].argument_classes);
    }
    free(function->instructions);
}
static IrFunction *clone_function(const IrFunction *input){
    IrFunction *copy = calloc(1, sizeof(*copy));
    if (!copy)
        return NULL;
    copy->id = input->id;
    copy->lexical_parent_id = input->lexical_parent_id;
    copy->return_size = input->return_size;
    copy->return_is_aggregate = input->return_is_aggregate;
    if (input->parameter_sizes){
        copy->parameter_sizes = malloc(input->parameter_count * sizeof(*copy->parameter_sizes));
        if (!copy->parameter_sizes)
            goto fail;
        memcpy(copy->parameter_sizes, input->parameter_sizes, input->parameter_count * sizeof(*copy->parameter_sizes));
    }
    if (input->parameter_kinds){
        copy->parameter_kinds = malloc(input->parameter_count * sizeof(*copy->parameter_kinds));
        if (!copy->parameter_kinds)
            goto fail;
        memcpy(copy->parameter_kinds, input->parameter_kinds, input->parameter_count * sizeof(*copy->parameter_kinds));
    }
    copy->name = copy_string(input->name);
    copy->parameter_count = input->parameter_count;
    copy->capture_count = input->capture_count;
    if (!copy->name)
        goto fail;
    if (input->parameter_count){
        copy->parameters = calloc(input->parameter_count, sizeof(*copy->parameters));
        copy->parameter_ids = malloc(input->parameter_count * sizeof(*copy->parameter_ids));
        if (!copy->parameters || !copy->parameter_ids)
            goto fail;
        memcpy(copy->parameter_ids, input->parameter_ids, input->parameter_count * sizeof(*copy->parameter_ids));
        for (size_t i = 0; i < input->parameter_count; i++){
            copy->parameters[i] = copy_string(input->parameters[i]);
            if (!copy->parameters[i])
                goto fail;
        }
    }
    if (input->capture_count){
        copy->captures = malloc(input->capture_count * sizeof(*copy->captures));
        if (!copy->captures)
            goto fail;
        memcpy(copy->captures, input->captures, input->capture_count * sizeof(*copy->captures));
    }
    if (input->instruction_count){
        copy->instructions = calloc(input->instruction_count, sizeof(*copy->instructions));
        if (!copy->instructions)
            goto fail;
        copy->instruction_count = input->instruction_count;
        for (size_t i = 0; i < input->instruction_count; i++){
            IrInstruction *cloned = clone_instruction(&input->instructions[i]);
            if (!cloned)
                goto fail;
            copy->instructions[i] = *cloned;
            free(cloned);
        }
    }
    return copy;
fail:
    free_function_contents(copy);
    free(copy);
    return NULL;
}
static IrModule *clone_module(const IrModule *input){
    IrModule *copy = ir_module_new();
    if (!copy)
        return NULL;
    if (input->function_count){
        copy->functions = calloc(input->function_count, sizeof(*copy->functions));
        if (!copy->functions){
            free(copy);
            return NULL;
        }
        copy->function_count = input->function_count;
        for (size_t i = 0; i < input->function_count; i++){
            IrFunction *cloned = clone_function(&input->functions[i]);
            if (!cloned){
                ir_module_free(copy);
                return NULL;
            }
            copy->functions[i] = *cloned;
            free(cloned);
        }
    }
    if (input->string_count){
        copy->strings = calloc(input->string_count, sizeof(*copy->strings));
        copy->string_lengths = malloc(input->string_count * sizeof(*copy->string_lengths));
        if (!copy->strings || !copy->string_lengths){
            ir_module_free(copy);
            return NULL;
        }
        copy->string_count = input->string_count;
        for (size_t i = 0; i < input->string_count; i++){
            copy->strings[i] = malloc(input->string_lengths[i] ? input->string_lengths[i] : 1);
            if (!copy->strings[i]){
                ir_module_free(copy);
                return NULL;
            }
            memcpy(copy->strings[i], input->strings[i], input->string_lengths[i]);
            copy->string_lengths[i] = input->string_lengths[i];
        }
    }
    return copy;
}
static IrOptStatus validate_as_opt(const IrModule *module){
    IrValidateStatus status = ir_validate(module);
    if (status == IR_VALID_OUT_OF_MEMORY)
        return IR_OPT_OUT_OF_MEMORY;
    return status == IR_VALID_OK ? IR_OPT_OK : IR_OPT_INVALID_IR;
}
static int compare_ints_opt(const void *a, const void *b){
    int left = *(const int *)a;
    int right = *(const int *)b;
    return (left > right) - (left < right);
}
static IrOptStatus push_id(int **ids, size_t *count, size_t *capacity, int id){
    if (*count == *capacity){
        size_t next_capacity = *capacity ? *capacity * 2 : 16;
        if (next_capacity < *capacity || next_capacity > SIZE_MAX / sizeof(**ids))
            return IR_OPT_OUT_OF_MEMORY;
        int *next = realloc(*ids, next_capacity * sizeof(**ids));
        if (!next)
            return IR_OPT_OUT_OF_MEMORY;
        *ids = next;
        *capacity = next_capacity;
    }
    (*ids)[(*count)++] = id;
    return IR_OPT_OK;
}
static int instruction_definition_opt(const IrInstruction *instruction){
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
static IrOptStatus collect_temp_ids(const IrFunction *function, int **ids_out, size_t *count_out){
    int *ids = NULL;
    size_t count = 0;
    size_t capacity = 0;
    IrOptStatus status = IR_OPT_OK;
    for (size_t i = 0; i < function->instruction_count && status == IR_OPT_OK; i++){
        const IrInstruction *instruction = &function->instructions[i];
        int definition = instruction_definition_opt(instruction);
        if (definition >= 0)
            status = push_id(&ids, &count, &capacity, definition);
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
            if (status == IR_OPT_OK)
                status = push_id(&ids, &count, &capacity, instruction->source1);
            break;
        case IR_BINARY:
        case IR_STORE_MEM:
            if (status == IR_OPT_OK)
                status = push_id(&ids, &count, &capacity, instruction->source1);
            if (status == IR_OPT_OK)
                status = push_id(&ids, &count, &capacity, instruction->source2);
            break;
        case IR_CALL:
            for (size_t a = 0; a < instruction->argument_count && status == IR_OPT_OK; a++)
                status = push_id(&ids, &count, &capacity, instruction->arguments[a]);
            break;
        case IR_INDIRECT_CALL:
            if (status == IR_OPT_OK)
                status = push_id(&ids, &count, &capacity, instruction->source1);
            for (size_t a = 0; a < instruction->argument_count && status == IR_OPT_OK; a++)
                status = push_id(&ids, &count, &capacity, instruction->arguments[a]);
            break;
        default:
            break;
        }
    }
    if (status != IR_OPT_OK){
        free(ids);
        return status;
    }
    if (count > 1)
        qsort(ids, count, sizeof(*ids), compare_ints_opt);
    size_t unique = 0;
    for (size_t i = 0; i < count; i++){
        if (i == 0 || ids[i] != ids[i - 1])
            ids[unique++] = ids[i];
    }
    *ids_out = ids;
    *count_out = unique;
    return IR_OPT_OK;
}
static int temp_column_opt(const int *ids, size_t count, int id){
    if (!count)
        return -1;
    const int *found = bsearch(&id, ids, count, sizeof(*ids), compare_ints_opt);
    return found ? (int)(found - ids) : -1;
}
static int is_block_start_opt(const IrFunction *function, size_t index){
    if (!index)
        return 1;
    const IrInstruction *current = &function->instructions[index];
    if (current->op == IR_LABEL)
        return 1;
    const IrInstruction *previous = &function->instructions[index - 1];
    return previous->op == IR_JUMP || previous->op == IR_BRANCH || previous->op == IR_RETURN;
}
static void clear_instruction_opt(IrInstruction *instruction){
    free(instruction->name);
    free(instruction->arguments);
    memset(instruction, 0, sizeof(*instruction));
    instruction->destination = -1;
    instruction->source1 = -1;
    instruction->source2 = -1;
    instruction->label = -1;
    instruction->variable_id = -1;
    instruction->function_id = -1;
}
static void turn_into_const(IrInstruction *instruction, double value){
    int destination = instruction->destination;
    clear_instruction_opt(instruction);
    instruction->op = IR_CONST;
    instruction->destination = destination;
    instruction->constant_value = value;
}
static int fold_unary_value(UnaryOp op, double value, double *result){
    switch (op){
    case UNARY_POSITIVE: *result = value; return 1;
    case UNARY_NEGATIVE: *result = -value; return 1;
    case UNARY_DEREF:
    case UNARY_ADDR:
        return 0;
    case UNARY_NOT: *result = value == 0.0 ? 1.0 : 0.0; return 1;
    }
    return 0;
}
static int fold_binary_value(BinaryOp op, double left, double right, double *result){
    double value = 0.0;
    switch (op){
    case BINARY_ADD: value = left + right; break;
    case BINARY_SUB: value = left - right; break;
    case BINARY_MUL: value = left * right; break;
    case BINARY_DIV:
        if (right == 0.0)
            return 0;
        value = left / right;
        break;
    case BINARY_POW:
        errno = 0;
        value = pow(left, right);
        if (errno == EDOM || errno == ERANGE)
            return 0;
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
        return 0;
    }
    if (!isfinite(value))
        return 0;
    *result = value;
    return 1;
}
static IrOptStatus fold_pass(IrFunction *function){
    int *ids = NULL;
    size_t id_count = 0;
    IrOptStatus status = collect_temp_ids(function, &ids, &id_count);
    if (status != IR_OPT_OK)
        return status;
    if (!id_count){
        free(ids);
        return IR_OPT_OK;
    }
    unsigned char *is_const = calloc(id_count, sizeof(*is_const));
    double *values = calloc(id_count, sizeof(*values));
    if (!is_const || !values){
        free(is_const);
        free(values);
        free(ids);
        return IR_OPT_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < function->instruction_count; i++){
        IrInstruction *instruction = &function->instructions[i];
        if (is_block_start_opt(function, i))
            memset(is_const, 0, id_count * sizeof(*is_const));
        int definition = instruction_definition_opt(instruction);
        int def_column = definition >= 0 ? temp_column_opt(ids, id_count, definition) : -1;
        if (instruction->op == IR_UNARY && !instruction->is_int && !instruction->is_bool){
            int source_column = temp_column_opt(ids, id_count, instruction->source1);
            double value = 0.0;
            if (source_column >= 0 && is_const[source_column] && fold_unary_value(instruction->unary_op, values[source_column], &value)){
                turn_into_const(instruction, value);
                if (def_column >= 0){
                    is_const[def_column] = 1;
                    values[def_column] = value;
                }
                continue;
            }
        } else if (instruction->op == IR_BINARY && !instruction->is_int && !instruction->is_bool){
            int left_column = temp_column_opt(ids, id_count, instruction->source1);
            int right_column = temp_column_opt(ids, id_count, instruction->source2);
            double value = 0.0;
            if (left_column >= 0 && right_column >= 0 && is_const[left_column] && is_const[right_column] &&
                fold_binary_value(instruction->binary_op, values[left_column], values[right_column], &value)){
                turn_into_const(instruction, value);
                if (def_column >= 0){
                    is_const[def_column] = 1;
                    values[def_column] = value;
                }
                continue;
            }
        } else if (instruction->op == IR_MOV && !instruction->is_int && !instruction->is_bool){
            int source_column = temp_column_opt(ids, id_count, instruction->source1);
            if (source_column >= 0 && is_const[source_column]){
                double value = values[source_column];
                turn_into_const(instruction, value);
                if (def_column >= 0){
                    is_const[def_column] = 1;
                    values[def_column] = value;
                }
                continue;
            }
        }
        if (instruction->op == IR_CONST && !instruction->is_int && !instruction->is_bool){
            if (def_column >= 0){
                is_const[def_column] = 1;
                values[def_column] = instruction->constant_value;
            }
        } else if (def_column >= 0){
            is_const[def_column] = 0;
        }
    }
    free(values);
    free(is_const);
    free(ids);
    return IR_OPT_OK;
}
static void replace_const_use(int *field, const int *ids, size_t id_count, const unsigned char *is_const, const double *values){
    int column = temp_column_opt(ids, id_count, *field);
    if (column < 0 || !is_const[column])
        return;
    for (size_t i = 0; i < id_count; i++){
        if (is_const[i] && values[i] == values[column] && signbit(values[i]) == signbit(values[column])){
            *field = ids[i];
            return;
        }
    }
}
static IrOptStatus propagate_pass(IrFunction *function){
    int *ids = NULL;
    size_t id_count = 0;
    IrOptStatus status = collect_temp_ids(function, &ids, &id_count);
    if (status != IR_OPT_OK)
        return status;
    if (!id_count){
        free(ids);
        return IR_OPT_OK;
    }
    unsigned char *is_const = calloc(id_count, sizeof(*is_const));
    double *values = calloc(id_count, sizeof(*values));
    if (!is_const || !values){
        free(is_const);
        free(values);
        free(ids);
        return IR_OPT_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < function->instruction_count; i++){
        IrInstruction *instruction = &function->instructions[i];
        if (is_block_start_opt(function, i))
            memset(is_const, 0, id_count * sizeof(*is_const));
        switch (instruction->op){
        case IR_MOV:
        case IR_STORE:
        case IR_DECLARE:
        case IR_UNARY:
        case IR_BRANCH:
        case IR_RETURN:
            replace_const_use(&instruction->source1, ids, id_count, is_const, values);
            break;
        case IR_BINARY:
            replace_const_use(&instruction->source1, ids, id_count, is_const, values);
            replace_const_use(&instruction->source2, ids, id_count, is_const, values);
            break;
        case IR_CALL:
            for (size_t a = 0; a < instruction->argument_count; a++)
                replace_const_use(&instruction->arguments[a], ids, id_count, is_const, values);
            break;
        case IR_INDIRECT_CALL:
            replace_const_use(&instruction->source1, ids, id_count, is_const, values);
            for (size_t a = 0; a < instruction->argument_count; a++)
                replace_const_use(&instruction->arguments[a], ids, id_count, is_const, values);
            break;
        default:
            break;
        }
        int definition = instruction_definition_opt(instruction);
        int def_column = definition >= 0 ? temp_column_opt(ids, id_count, definition) : -1;
        if (instruction->op == IR_CONST && !instruction->is_int && !instruction->is_bool){
            if (def_column >= 0){
                is_const[def_column] = 1;
                values[def_column] = instruction->constant_value;
            }
        } else if (instruction->op == IR_MOV && !instruction->is_int && !instruction->is_bool){
            int source_column = temp_column_opt(ids, id_count, instruction->source1);
            if (def_column >= 0){
                if (source_column >= 0 && is_const[source_column]){
                    is_const[def_column] = 1;
                    values[def_column] = values[source_column];
                } else {
                    is_const[def_column] = 0;
                }
            }
        } else if (def_column >= 0){
            is_const[def_column] = 0;
        }
    }
    free(values);
    free(is_const);
    free(ids);
    return IR_OPT_OK;
}
static void replace_copy_use(int *field, const int *ids, size_t id_count, const int *copy_source, const unsigned char *copy_valid){
    int column = temp_column_opt(ids, id_count, *field);
    if (column >= 0 && copy_valid[column] && copy_source[column] >= 0)
        *field = ids[copy_source[column]];
}
static IrOptStatus copy_pass(IrFunction *function){
    int *ids = NULL;
    size_t id_count = 0;
    IrOptStatus status = collect_temp_ids(function, &ids, &id_count);
    if (status != IR_OPT_OK)
        return status;
    if (!id_count){
        free(ids);
        return IR_OPT_OK;
    }
    int *copy_source = malloc(id_count * sizeof(*copy_source));
    unsigned char *copy_valid = calloc(id_count, sizeof(*copy_valid));
    int *copy_head = malloc(id_count * sizeof(*copy_head));
    int *copy_next = malloc(id_count * sizeof(*copy_next));
    if (!copy_source || !copy_valid || !copy_head || !copy_next){
        free(copy_source);
        free(copy_valid);
        free(copy_head);
        free(copy_next);
        free(ids);
        return IR_OPT_OUT_OF_MEMORY;
    }
    for (size_t k = 0; k < id_count; k++){
        copy_head[k] = -1;
        copy_next[k] = -1;
    }
    for (size_t i = 0; i < function->instruction_count; i++){
        IrInstruction *instruction = &function->instructions[i];
        if (is_block_start_opt(function, i))
            memset(copy_valid, 0, id_count * sizeof(*copy_valid));
        switch (instruction->op){
        case IR_MOV:
        case IR_STORE:
        case IR_DECLARE:
        case IR_UNARY:
        case IR_BRANCH:
        case IR_RETURN:
            replace_copy_use(&instruction->source1, ids, id_count, copy_source, copy_valid);
            break;
        case IR_BINARY:
            replace_copy_use(&instruction->source1, ids, id_count, copy_source, copy_valid);
            replace_copy_use(&instruction->source2, ids, id_count, copy_source, copy_valid);
            break;
        case IR_CALL:
            for (size_t a = 0; a < instruction->argument_count; a++)
                replace_copy_use(&instruction->arguments[a], ids, id_count, copy_source, copy_valid);
            break;
        case IR_INDIRECT_CALL:
            replace_copy_use(&instruction->source1, ids, id_count, copy_source, copy_valid);
            for (size_t a = 0; a < instruction->argument_count; a++)
                replace_copy_use(&instruction->arguments[a], ids, id_count, copy_source, copy_valid);
            break;
        default:
            break;
        }
        int definition = instruction_definition_opt(instruction);
        int def_column = definition >= 0 ? temp_column_opt(ids, id_count, definition) : -1;
        if (def_column >= 0){
            copy_valid[def_column] = 0;
            for (int k = copy_head[def_column]; k >= 0; k = copy_next[k]){
                if (copy_valid[k] && copy_source[k] == def_column)
                    copy_valid[k] = 0;
            }
            copy_head[def_column] = -1;
            if (instruction->op == IR_MOV){
                int source_column = temp_column_opt(ids, id_count, instruction->source1);
                if (source_column >= 0 && source_column != def_column){
                    copy_source[def_column] = source_column;
                    copy_valid[def_column] = 1;
                    copy_next[def_column] = copy_head[source_column];
                    copy_head[source_column] = def_column;
                }
            }
        }
    }
    free(copy_valid);
    free(copy_source);
    free(copy_head);
    free(copy_next);
    free(ids);
    return IR_OPT_OK;
}
static void turn_into_mov(IrInstruction *instruction, int source){
    int destination = instruction->destination;
    clear_instruction_opt(instruction);
    instruction->op = IR_MOV;
    instruction->destination = destination;
    instruction->source1 = source;
}
static IrOptStatus algebraic_pass(IrFunction *function){
    int *ids = NULL;
    size_t id_count = 0;
    IrOptStatus status = collect_temp_ids(function, &ids, &id_count);
    if (status != IR_OPT_OK)
        return status;
    if (!id_count){
        free(ids);
        return IR_OPT_OK;
    }
    unsigned char *is_const = calloc(id_count, sizeof(*is_const));
    double *values = calloc(id_count, sizeof(*values));
    if (!is_const || !values){
        free(is_const);
        free(values);
        free(ids);
        return IR_OPT_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < function->instruction_count; i++){
        IrInstruction *instruction = &function->instructions[i];
        if (is_block_start_opt(function, i))
            memset(is_const, 0, id_count * sizeof(*is_const));
        int definition = instruction_definition_opt(instruction);
        int def_column = definition >= 0 ? temp_column_opt(ids, id_count, definition) : -1;
        if (instruction->op == IR_BINARY && !instruction->is_int && !instruction->is_bool){
            int left_column = temp_column_opt(ids, id_count, instruction->source1);
            int right_column = temp_column_opt(ids, id_count, instruction->source2);
            int left_const = left_column >= 0 && is_const[left_column];
            int right_const = right_column >= 0 && is_const[right_column];
            BinaryOp op = instruction->binary_op;
            if (op == BINARY_SUB && right_const && values[right_column] == 0.0 && !signbit(values[right_column])){
                int source = instruction->source1;
                turn_into_mov(instruction, source);
            } else if (op == BINARY_MUL && right_const && values[right_column] == 1.0){
                int source = instruction->source1;
                turn_into_mov(instruction, source);
            } else if (op == BINARY_MUL && left_const && values[left_column] == 1.0){
                int source = instruction->source2;
                turn_into_mov(instruction, source);
            } else if (op == BINARY_DIV && right_const && values[right_column] == 1.0){
                int source = instruction->source1;
                turn_into_mov(instruction, source);
            }
        }
        if (instruction->op == IR_CONST && !instruction->is_int && !instruction->is_bool){
            if (def_column >= 0){
                is_const[def_column] = 1;
                values[def_column] = instruction->constant_value;
            }
        } else if (instruction->op == IR_MOV && !instruction->is_int && !instruction->is_bool){
            int source_column = temp_column_opt(ids, id_count, instruction->source1);
            if (def_column >= 0){
                if (source_column >= 0 && is_const[source_column]){
                    is_const[def_column] = 1;
                    values[def_column] = values[source_column];
                } else {
                    is_const[def_column] = 0;
                }
            }
        } else if (def_column >= 0){
            is_const[def_column] = 0;
        }
    }
    free(values);
    free(is_const);
    free(ids);
    return IR_OPT_OK;
}
typedef struct {
    int label;
    size_t index;
} OptLabel;
static int compare_opt_labels(const void *a, const void *b){
    const OptLabel *left = a;
    const OptLabel *right = b;
    return (left->label > right->label) - (left->label < right->label);
}
static IrOptStatus unreachable_pass(IrFunction *function){
    size_t count = function->instruction_count;
    if (!count)
        return IR_OPT_OK;
    OptLabel *labels = NULL;
    size_t label_count = 0;
    for (size_t i = 0; i < count; i++){
        if (function->instructions[i].op == IR_LABEL)
            label_count++;
    }
    if (label_count){
        if (label_count > SIZE_MAX / sizeof(*labels))
            return IR_OPT_OUT_OF_MEMORY;
        labels = malloc(label_count * sizeof(*labels));
        if (!labels)
            return IR_OPT_OUT_OF_MEMORY;
        size_t next = 0;
        for (size_t i = 0; i < count; i++){
            if (function->instructions[i].op == IR_LABEL){
                labels[next].label = function->instructions[i].label;
                labels[next].index = i;
                next++;
            }
        }
        if (label_count > 1)
            qsort(labels, label_count, sizeof(*labels), compare_opt_labels);
    }
    unsigned char *reachable = calloc(count, sizeof(*reachable));
    size_t *stack = malloc(count * sizeof(*stack));
    if (!reachable || !stack){
        free(reachable);
        free(stack);
        free(labels);
        return IR_OPT_OUT_OF_MEMORY;
    }
    size_t depth = 0;
    stack[depth++] = 0;
    reachable[0] = 1;
    while (depth){
        size_t index = stack[--depth];
        const IrInstruction *instruction = &function->instructions[index];
        size_t successors[2];
        size_t successor_count = 0;
        if (instruction->op == IR_RETURN){
            successor_count = 0;
        } else if (instruction->op == IR_JUMP || instruction->op == IR_BRANCH){
            OptLabel key;
            key.label = instruction->label;
            key.index = 0;
            const OptLabel *found = label_count ? bsearch(&key, labels, label_count, sizeof(*labels), compare_opt_labels) : NULL;
            if (found)
                successors[successor_count++] = found->index;
            if (instruction->op == IR_BRANCH && index + 1 < count)
                successors[successor_count++] = index + 1;
        } else if (index + 1 < count){
            successors[successor_count++] = index + 1;
        }
        for (size_t s = 0; s < successor_count; s++){
            if (!reachable[successors[s]]){
                reachable[successors[s]] = 1;
                stack[depth++] = successors[s];
            }
        }
    }
    free(labels);
    free(stack);
    size_t kept = 0;
    for (size_t i = 0; i < count; i++){
        if (reachable[i]){
            function->instructions[kept++] = function->instructions[i];
        } else {
            free(function->instructions[i].name);
            free(function->instructions[i].arguments);
        }
    }
    free(reachable);
    function->instruction_count = kept;
    return IR_OPT_OK;
}
static int instruction_uses_temp(const IrInstruction *instruction, int id){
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
        return instruction->source1 == id;
    case IR_STORE_MEM:
        return instruction->source1 == id || instruction->source2 == id;
    case IR_BINARY:
        return instruction->source1 == id || instruction->source2 == id;
    case IR_INDIRECT_CALL:
        if (instruction->source1 == id)
            return 1;
        for (size_t i = 0; i < instruction->argument_count; i++){
            if (instruction->arguments[i] == id)
                return 1;
        }
        return 0;
    case IR_CALL:
        for (size_t i = 0; i < instruction->argument_count; i++){
            if (instruction->arguments[i] == id)
                return 1;
        }
        return 0;
    default:
        return 0;
    }
}
static int is_removable_dead(const IrInstruction *instruction){
    if (instruction->destination == 0)
        return 0;
    switch (instruction->op){
    case IR_CONST:
    case IR_MOV:
    case IR_UNARY:
        return 1;
    case IR_BINARY:
        return instruction->binary_op == BINARY_EQ || instruction->binary_op == BINARY_NE ||
               instruction->binary_op == BINARY_LT || instruction->binary_op == BINARY_LE ||
               instruction->binary_op == BINARY_GT || instruction->binary_op == BINARY_GE ||
               instruction->binary_op == BINARY_AND || instruction->binary_op == BINARY_OR;
    default:
        return 0;
    }
}
static IrOptStatus append_use_temp(int **buffer, size_t *capacity, size_t *count, int temp){
    if (*count == *capacity){
        size_t next = *capacity ? *capacity * 2 : 16;
        int *grown = realloc(*buffer, next * sizeof(*grown));
        if (!grown)
            return IR_OPT_OUT_OF_MEMORY;
        *buffer = grown;
        *capacity = next;
    }
    (*buffer)[(*count)++] = temp;
    return IR_OPT_OK;
}
static IrOptStatus collect_instr_uses(const IrInstruction *instruction, int **buffer, size_t *capacity, size_t *count){
    *count = 0;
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
        return append_use_temp(buffer, capacity, count, instruction->source1);
    case IR_STORE_MEM:
    case IR_BINARY:
        if (append_use_temp(buffer, capacity, count, instruction->source1) != IR_OPT_OK)
            return IR_OPT_OUT_OF_MEMORY;
        return append_use_temp(buffer, capacity, count, instruction->source2);
    case IR_INDIRECT_CALL:
        if (append_use_temp(buffer, capacity, count, instruction->source1) != IR_OPT_OK)
            return IR_OPT_OUT_OF_MEMORY;
        for (size_t a = 0; a < instruction->argument_count; a++){
            if (append_use_temp(buffer, capacity, count, instruction->arguments[a]) != IR_OPT_OK)
                return IR_OPT_OUT_OF_MEMORY;
        }
        return IR_OPT_OK;
    case IR_CALL:
        for (size_t a = 0; a < instruction->argument_count; a++){
            if (append_use_temp(buffer, capacity, count, instruction->arguments[a]) != IR_OPT_OK)
                return IR_OPT_OUT_OF_MEMORY;
        }
        return IR_OPT_OK;
    default:
        return IR_OPT_OK;
    }
}
/* Mark-and-sweep dead code elimination: side-effecting and
 * non-removable instructions arelive roots; liveness propagates
 * through uses to definitions. One worklist pass replaces the
 * previous repeated whole-function liveness analyses. */
static IrOptStatus dead_pass(IrFunction *function){
    size_t count = function->instruction_count;
    if (!count)
        return IR_OPT_OK;
    int *ids = NULL;
    size_t id_count = 0;
    IrOptStatus status = collect_temp_ids(function, &ids, &id_count);
    if (status != IR_OPT_OK)
        return status;
    if (!id_count){
        free(ids);
        return IR_OPT_OK;
    }
    int *def_head = malloc(id_count * sizeof(*def_head));
    int *def_next = malloc(count * sizeof(*def_next));
    unsigned char *live = calloc(count, sizeof(*live));
    size_t *stack = malloc(count * sizeof(*stack));
    int *use_temps = NULL;
    size_t use_capacity = 0;
    if (!def_head || !def_next || !live || !stack){
        free(def_head);
        free(def_next);
        free(live);
        free(stack);
        free(ids);
        return IR_OPT_OUT_OF_MEMORY;
    }
    for (size_t c = 0; c < id_count; c++)
        def_head[c] = -1;
    for (size_t i = 0; i < count; i++){
        def_next[i] = -1;
        int definition = instruction_definition_opt(&function->instructions[i]);
        int column = definition >= 0 ? temp_column_opt(ids, id_count, definition) : -1;
        if (column >= 0){
            def_next[i] = def_head[column];
            def_head[column] = (int)i;
        }
    }
    size_t depth = 0;
    for (size_t i = 0; i < count; i++){
        if (!is_removable_dead(&function->instructions[i])){
            live[i] = 1;
            stack[depth++] = i;
        }
    }
    while (depth && status == IR_OPT_OK){
        size_t index = stack[--depth];
        size_t use_count = 0;
        status = collect_instr_uses(&function->instructions[index], &use_temps, &use_capacity, &use_count);
        for (size_t u = 0; u < use_count && status == IR_OPT_OK; u++){
            int column = temp_column_opt(ids, id_count, use_temps[u]);
            if (column < 0)
                continue;
            for (int def = def_head[column]; def >= 0; def = def_next[def]){
                if (!live[def]){
                    live[def] = 1;
                    stack[depth++] = (size_t)def;
                }
            }
        }
    }
    if (status == IR_OPT_OK){
        size_t kept = 0;
        for (size_t i = 0; i < count; i++){
            IrInstruction *instruction = &function->instructions[i];
            if (is_removable_dead(instruction) && !live[i]){
                free(instruction->name);
                free(instruction->arguments);
            } else {
                function->instructions[kept++] = *instruction;
            }
        }
        function->instruction_count = kept;
    }
    free(use_temps);
    free(def_head);
    free(def_next);
    free(live);
    free(stack);
    free(ids);
    return status;
}
/* Self-tail-call elimination: a direct call to the enclosing
 * function whose result is returned immediately becomes stores
 * to the parameter variables plus a jump to a fresh entry label,
 * turning bounded-stack recursion into a loop. Only scalar,
 * capture-free, top-level functions participate; argument temps
 * are computed before the call, so the stores are parallel-safe. */
static IrOptStatus tail_call_pass(IrFunction *function){
    if (function->capture_count || function->lexical_parent_id > 0 || function->return_is_aggregate)
        return IR_OPT_OK;
    /* ir_lower leaves scalar parameter sizes at zero and records
     * byte sizes only for aggregate parameters. */
    if (function->parameter_sizes){
        for (size_t i = 0; i < function->parameter_count; i++){
            if (function->parameter_sizes[i] != 0)
                return IR_OPT_OK;
        }
    }
    for (size_t i = 0; i < function->instruction_count; i++){
        const IrInstruction *instruction = &function->instructions[i];
        if (instruction->op != IR_DECLARE || !instruction->array_length)
            continue;
        for (size_t pi = 0; pi < function->parameter_count; pi++){
            if (function->parameter_ids && function->parameter_ids[pi] == instruction->variable_id)
                return IR_OPT_OK;
        }
    }
    int max_label = -1;
    for (size_t i = 0; i < function->instruction_count; i++){
        if (function->instructions[i].op == IR_LABEL && function->instructions[i].label > max_label)
            max_label = function->instructions[i].label;
    }
    typedef struct { size_t call_index; size_t span; } TailSite;
    TailSite *sites = NULL;
    size_t site_count = 0;
    size_t site_capacity = 0;
    for (size_t i = 0; i + 1 < function->instruction_count; i++){
        const IrInstruction *call = &function->instructions[i];
        if (call->op != IR_CALL || call->function_id != function->id)
            continue;
        if (call->argument_count != function->parameter_count || !function->parameter_ids)
            continue;
        size_t span = 0;
        const IrInstruction *next = &function->instructions[i + 1];
        if (next->op == IR_RETURN && next->source1 == call->destination){
            span = 2;
        } else if (next->op == IR_MOV && next->source1 == call->destination && next->destination == 0 &&
                   i + 2 < function->instruction_count &&
                   function->instructions[i + 2].op == IR_RETURN &&
                   function->instructions[i + 2].source1 == next->destination){
            span = 3;
        }
        if (!span)
            continue;
        if (site_count == site_capacity){
            size_t next_cap = site_capacity ? site_capacity * 2 : 8;
            TailSite *grown = realloc(sites, next_cap * sizeof(*grown));
            if (!grown){
                free(sites);
                return IR_OPT_OUT_OF_MEMORY;
            }
            sites = grown;
            site_capacity = next_cap;
        }
        sites[site_count].call_index = i;
        sites[site_count].span = span;
        site_count++;
    }
    if (!site_count){
        free(sites);
        return IR_OPT_OK;
    }
    int entry_label = max_label + 1;
    IrInstruction *grown = realloc(function->instructions,
        (function->instruction_count + 1) * sizeof(*grown));
    if (!grown){
        free(sites);
        return IR_OPT_OUT_OF_MEMORY;
    }
    function->instructions = grown;
    /* The validator requires the result-slot constant first;
     * the entry label goes right after those initializations. */
    size_t insert_at = 0;
    while (insert_at < function->instruction_count &&
           function->instructions[insert_at].op == IR_CONST &&
           function->instructions[insert_at].destination == 0)
        insert_at++;
    memmove(&function->instructions[insert_at + 1], &function->instructions[insert_at],
            (function->instruction_count - insert_at) * sizeof(*function->instructions));
    memset(&function->instructions[insert_at], 0, sizeof(function->instructions[insert_at]));
    function->instructions[insert_at].op = IR_LABEL;
    function->instructions[insert_at].destination = -1;
    function->instructions[insert_at].source1 = -1;
    function->instructions[insert_at].source2 = -1;
    function->instructions[insert_at].label = entry_label;
    function->instructions[insert_at].variable_id = -1;
    function->instructions[insert_at].function_id = -1;
    function->instruction_count++;
    for (size_t si = site_count; si > 0; si--){
        size_t call_index = sites[si - 1].call_index + 1;
        size_t span = sites[si - 1].span;
        IrInstruction *call = &function->instructions[call_index];
        size_t param_count = function->parameter_count;
        size_t replacement_count = param_count + 1;
        int *arguments = malloc(param_count * sizeof(*arguments));
        int *arg_is_int = malloc((param_count ? param_count : 1) * sizeof(*arg_is_int));
        int *arg_is_bool = malloc((param_count ? param_count : 1) * sizeof(*arg_is_bool));
        if (!arguments || !arg_is_int || !arg_is_bool){
            free(arguments);
            free(arg_is_int);
            free(arg_is_bool);
            free(sites);
            return IR_OPT_OUT_OF_MEMORY;
        }
        for (size_t pi = 0; pi < param_count; pi++){
            arguments[pi] = call->arguments[pi];
            int kind = function->parameter_kinds ? function->parameter_kinds[pi] : 0;
            arg_is_int[pi] = kind == 1;
            arg_is_bool[pi] = kind == 2;
            if (!function->parameter_kinds){
                for (size_t j = 0; j < function->instruction_count; j++){
                    const IrInstruction *candidate = &function->instructions[j];
                    if (candidate->op == IR_LOAD && candidate->variable_id == function->parameter_ids[pi]){
                        arg_is_int[pi] = candidate->is_int;
                        arg_is_bool[pi] = candidate->is_bool;
                        break;
                    }
                }
            }
        }
        size_t old_count = function->instruction_count;
        size_t new_count = old_count - span + replacement_count;
        IrInstruction *resized = realloc(function->instructions, new_count * sizeof(*resized));
        if (!resized){
            free(arguments);
            free(arg_is_int);
            free(arg_is_bool);
            free(sites);
            return IR_OPT_OUT_OF_MEMORY;
        }
        function->instructions = resized;
        for (size_t k = call_index; k < call_index + span; k++){
            free(function->instructions[k].name);
            free(function->instructions[k].arguments);
            free(function->instructions[k].argument_sizes);
            free(function->instructions[k].argument_classes);
        }
        memmove(&function->instructions[call_index + replacement_count],
                &function->instructions[call_index + span],
                (old_count - call_index - span) * sizeof(*function->instructions));
        for (size_t pi = 0; pi < param_count; pi++){
            IrInstruction *store = &function->instructions[call_index + pi];
            memset(store, 0, sizeof(*store));
            store->op = IR_STORE;
            store->destination = -1;
            store->source1 = arguments[pi];
            store->source2 = -1;
            store->label = -1;
            store->variable_id = function->parameter_ids[pi];
            store->function_id = -1;
            store->is_int = arg_is_int[pi];
            store->is_bool = arg_is_bool[pi];
            store->name = function->parameters && function->parameters[pi] ? copy_string(function->parameters[pi]) : NULL;
        }
        IrInstruction *jump = &function->instructions[call_index + param_count];
        memset(jump, 0, sizeof(*jump));
        jump->op = IR_JUMP;
        jump->destination = -1;
        jump->source1 = -1;
        jump->source2 = -1;
        jump->label = entry_label;
        jump->variable_id = -1;
        jump->function_id = -1;
        function->instruction_count = new_count;
        free(arguments);
        free(arg_is_int);
        free(arg_is_bool);
    }
    free(sites);
    return IR_OPT_OK;
}
static double ir_profile_now(void){
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
static void ir_profile_pass(const char *name, double started, const IrFunction *function){
    static int enabled = -1;
    if (enabled < 0)
        enabled = getenv("NOLL_PROFILE") != NULL;
    if (enabled)
        fprintf(stderr, "ir_opt pass=%s ms=%.3f instrs=%zu\n", name,
                (ir_profile_now() - started) * 1e3, function->instruction_count);
}
#define IR_PROFILE_BEGIN() double profile_started_ = ir_profile_now()
#define IR_PROFILE_END(name) ir_profile_pass(name, profile_started_, function)
static IrOptStatus optimize_function_inplace(IrFunction *function, const IrOptOptions *options){
    if (options->tail_call){
        IrOptStatus status = tail_call_pass(function);
        if (status != IR_OPT_OK)
            return status;
    }
    if (options->unreachable_code){
        IR_PROFILE_BEGIN();
        IrOptStatus status = unreachable_pass(function);
        IR_PROFILE_END("unreachable");
        if (status != IR_OPT_OK)
            return status;
    }
    if (options->constant_folding){
        IR_PROFILE_BEGIN();
        IrOptStatus status = fold_pass(function);
        IR_PROFILE_END("fold");
        if (status != IR_OPT_OK)
            return status;
    }
    if (options->constant_propagation){
        IR_PROFILE_BEGIN();
        IrOptStatus status = propagate_pass(function);
        IR_PROFILE_END("propagate");
        if (status != IR_OPT_OK)
            return status;
    }
    if (options->copy_propagation){
        IR_PROFILE_BEGIN();
        IrOptStatus status = copy_pass(function);
        IR_PROFILE_END("copy");
        if (status != IR_OPT_OK)
            return status;
    }
    if (options->algebraic){
        IR_PROFILE_BEGIN();
        IrOptStatus status = algebraic_pass(function);
        IR_PROFILE_END("algebraic");
        if (status != IR_OPT_OK)
            return status;
    }
    if (options->dead_code){
        IR_PROFILE_BEGIN();
        IrOptStatus status = dead_pass(function);
        IR_PROFILE_END("dead");
        if (status != IR_OPT_OK)
            return status;
    }
    return IR_OPT_OK;
}
IrOptOptions ir_opt_default_options(void){
    IrOptOptions options;
    memset(&options, 0, sizeof(options));
    options.constant_folding = 1;
    options.constant_propagation = 1;
    options.copy_propagation = 1;
    options.dead_code = 1;
    options.unreachable_code = 1;
    options.algebraic = 1;
    options.tail_call = 1;
    return options;
}

/* ---- Small-function inlining (driver opt-in pass) ---- */
typedef struct {
    int *ids;
    int *mapped;
    size_t count;
    size_t capacity;
} IdMap;
static int idmap_get(IdMap *map, int id, int *is_new){
    for (size_t i = 0; i < map->count; i++){
        if (map->ids[i] == id){
            *is_new = 0;
            return map->mapped[i];
        }
    }
    *is_new = 1;
    return -1;
}
static int idmap_put(IdMap *map, int id, int mapped){
    if (map->count == map->capacity){
        size_t next = map->capacity ? map->capacity * 2 : 16;
        int *ids = realloc(map->ids, next * sizeof(*ids));
        int *mapped = realloc(map->mapped, next * sizeof(*mapped));
        if (!ids || !mapped){
            free(ids ? ids : map->ids);
            free(mapped ? mapped : map->mapped);
            map->ids = NULL;
            map->mapped = NULL;
            map->count = 0;
            map->capacity = 0;
            return 0;
        }
        map->ids = ids;
        map->mapped = mapped;
        map->capacity = next;
    }
    map->ids[map->count] = id;
    map->mapped[map->count] = mapped;
    map->count++;
    return 1;
}
static void idmap_free(IdMap *map){
    free(map->ids);
    free(map->mapped);
    memset(map, 0, sizeof(*map));
}
static int inline_reaches(const IrModule *module, size_t from, size_t target, unsigned char *visited){
    if (visited[from])
        return 0;
    visited[from] = 1;
    const IrFunction *fn = &module->functions[from];
    for (size_t i = 0; i < fn->instruction_count; i++){
        const IrInstruction *in = &fn->instructions[i];
        if (in->op != IR_CALL || in->function_id < 0)
            continue;
        for (size_t t = 0; t < module->function_count; t++){
            if (module->functions[t].id == in->function_id &&
                inline_reaches(module, t, target, visited))
                return 1;
        }
    }
    return 0;
}
static int inline_eligible(const IrModule *module, size_t callee_index, size_t max_instructions){
    const IrFunction *callee = &module->functions[callee_index];
    if (callee->lexical_parent_id > 0 || callee->capture_count || callee->return_is_aggregate)
        return 0;
    /* Direct callees must also be capture-free top-level
     * functions: inlining removes this frame from the static
     * link chain, so a nested capturing callee would break. */
    for (size_t i = 0; i < callee->instruction_count; i++){
        const IrInstruction *in = &callee->instructions[i];
        if (in->op != IR_CALL || in->function_id < 0)
            continue;
        for (size_t t = 0; t < module->function_count; t++){
            if (module->functions[t].id == in->function_id &&
                (module->functions[t].capture_count || module->functions[t].lexical_parent_id > 0))
                return 0;
        }
    }
    if (!callee->instruction_count || callee->instruction_count > max_instructions)
        return 0;
    unsigned char *visited = calloc(module->function_count ? module->function_count : 1, 1);
    if (!visited)
        return 0;
    visited[callee_index] = 1;
    int reaches_self = 0;
    for (size_t i = 0; i < callee->instruction_count && !reaches_self; i++){
        const IrInstruction *in = &callee->instructions[i];
        if (in->op != IR_CALL || in->function_id < 0)
            continue;
        for (size_t t = 0; t < module->function_count; t++){
            if (module->functions[t].id == in->function_id &&
                inline_reaches(module, t, callee_index, visited)){
                reaches_self = 1;
                break;
            }
            if (t == callee_index && module->functions[t].id == in->function_id)
                reaches_self = 1;
        }
    }
    free(visited);
    return !reaches_self;
}
static int inline_max_temp(const IrFunction *function){
    int best = -1;
    for (size_t i = 0; i < function->instruction_count; i++)
        if (function->instructions[i].destination > best)
            best = function->instructions[i].destination;
    return best;
}
static int inline_max_var(const IrFunction *function){
    int best = -1;
    for (size_t i = 0; i < function->instruction_count; i++)
        if (function->instructions[i].variable_id > best)
            best = function->instructions[i].variable_id;
    for (size_t i = 0; i < function->parameter_count; i++)
        if (function->parameter_ids && function->parameter_ids[i] > best)
            best = function->parameter_ids[i];
    return best;
}
static int inline_max_label(const IrFunction *function){
    int best = -1;
    for (size_t i = 0; i < function->instruction_count; i++)
        if (function->instructions[i].op == IR_LABEL && function->instructions[i].label > best)
            best = function->instructions[i].label;
    return best;
}
static int inline_remap_temp(IdMap *map, int *next_temp, int id){
    if (id < 0)
        return -1;
    int is_new = 0;
    int mapped = idmap_get(map, id, &is_new);
    if (!is_new)
        return mapped;
    mapped = (*next_temp)++;
    if (!idmap_put(map, id, mapped))
        return -2;
    return mapped;
}
static int *inline_remap_ptr(IdMap *map, int *next, int *value){
    if (*value < 0)
        return value;
    int mapped = inline_remap_temp(map, next, *value);
    if (mapped >= 0)
        *value = mapped;
    return value;
}

static IrInstruction *inline_make_instr(IrOp op){
    IrInstruction *instruction = calloc(1, sizeof(*instruction));
    if (!instruction)
        return NULL;
    instruction->op = op;
    instruction->destination = -1;
    instruction->source1 = -1;
    instruction->source2 = -1;
    instruction->label = -1;
    instruction->variable_id = -1;
    instruction->function_id = -1;
    return instruction;
}
static void inline_free_list(IrInstruction **items, size_t count){
    for (size_t i = 0; i < count; i++){
        IrInstruction *in = items[i];
        free(in->name);
        free(in->arguments);
        free(in->argument_sizes);
        free(in->argument_classes);
        free(in);
    }
    free(items);
}
static int inline_push(IrInstruction ***items, size_t *count, size_t *capacity, IrInstruction *instruction){
    if (*count == *capacity){
        size_t next = *capacity ? *capacity * 2 : 32;
        IrInstruction **grown = realloc(*items, next * sizeof(*grown));
        if (!grown)
            return 0;
        *items = grown;
        *capacity = next;
    }
    (*items)[(*count)++] = instruction;
    return 1;
}
IrOptStatus ir_inline_small(IrModule *module){
    return ir_inline_small_with_limit(module, 96);
}
IrOptStatus ir_inline_small_with_limit(IrModule *module, size_t max_instructions){
    if (!module)
        return IR_OPT_INVALID_MODULE;
    for (size_t ci = 0; ci < module->function_count; ci++){
        IrFunction *caller = &module->functions[ci];
        int inlined_here = 0;
        int progress = 1;
        while (progress && inlined_here < 48){
            progress = 0;
            size_t site = 0;
            size_t callee_index = 0;
            int found = 0;
            for (size_t i = 0; i < caller->instruction_count && !found; i++){
                IrInstruction *call = &caller->instructions[i];
                if (call->op != IR_CALL || call->function_id < 0)
                    continue;
                for (size_t t = 0; t < module->function_count; t++){
                    if (module->functions[t].id == call->function_id){
                        if (call->argument_count == module->functions[t].parameter_count &&
                            inline_eligible(module, t, max_instructions)){
                            site = i;
                            callee_index = t;
                            found = 1;
                        }
                        break;
                    }
                }
            }
            if (!found)
                break;
            IrFunction *callee = &module->functions[callee_index];
            IrInstruction *call = &caller->instructions[site];
            int call_dest = call->destination;
            int *call_args = NULL;
            size_t call_arg_count = call->argument_count;
            if (call_arg_count){
                call_args = malloc(call_arg_count * sizeof(*call_args));
                if (!call_args)
                    return IR_OPT_OUT_OF_MEMORY;
                memcpy(call_args, call->arguments, call_arg_count * sizeof(*call_args));
            }
            int next_temp = inline_max_temp(caller) + 1;
            int next_var = inline_max_var(caller) + 1;
            int next_label = inline_max_label(caller) + 1;
            int label_exit = next_label++;
            IdMap tempmap = {0};
            IdMap labelmap = {0};
            IdMap varmap = {0};
            IrInstruction **list = NULL;
            size_t list_count = 0;
            size_t list_capacity = 0;
            int oom = 0;
            /* Parameters never stored in the callee are substituted
             * directly: LOADs of them become MOVs from the caller's
             * argument temp, avoiding a slot round-trip. */
            unsigned char *param_substituted = NULL;
            if (callee->parameter_count){
                param_substituted = calloc(callee->parameter_count, 1);
                if (!param_substituted)
                    oom = 1;
                for (size_t pi = 0; pi < callee->parameter_count && !oom; pi++){
                    int stored = 0;
                    for (size_t ii = 0; ii < callee->instruction_count; ii++){
                        const IrInstruction *cand = &callee->instructions[ii];
                        if (cand->op == IR_STORE && cand->variable_id == callee->parameter_ids[pi])
                            stored = 1;
                    }
                    param_substituted[pi] = stored ? 0 : 1;
                }
            }
            /* Parameter stores: callee param variables get the caller's argument temps. */
            for (size_t pi = 0; pi < callee->parameter_count && !oom; pi++){
                if (param_substituted && param_substituted[pi])
                    continue;
                int is_new = 0;
                int mapped_var = idmap_get(&varmap, callee->parameter_ids[pi], &is_new);
                if (is_new){
                    mapped_var = next_var++;
                    if (!idmap_put(&varmap, callee->parameter_ids[pi], mapped_var))
                        oom = 1;
                }
                IrInstruction *store = inline_make_instr(IR_STORE);
                if (!store){
                    oom = 1;
                    break;
                }
                store->op = IR_DECLARE;
                store->variable_id = mapped_var;
                store->source1 = call_args[pi];
                if (callee->parameter_sizes && callee->parameter_sizes[pi])
                    store->array_length = (callee->parameter_sizes[pi] + 7) / 8;
                int kind = callee->parameter_kinds ? callee->parameter_kinds[pi] : 0;
                store->is_int = kind == 1;
                store->is_bool = kind == 2;
                store->name = copy_string(callee->parameters[pi]);
                if (!store->name)
                    oom = 1;
                else if (!inline_push(&list, &list_count, &list_capacity, store))
                    oom = 1;
                if (oom && store->name){
                    /* store already owned by list on push success only */
                }
                if (oom && !store->name)
                    free(store);
            }
            for (size_t i = 0; i < callee->instruction_count && !oom; i++){
                const IrInstruction *src = &callee->instructions[i];
                if (src->op == IR_RETURN){
                    if (!callee->return_is_aggregate){
                        IrInstruction *mov = inline_make_instr(IR_MOV);
                        if (!mov){
                            oom = 1;
                            break;
                        }
                        mov->destination = call_dest;
                        int mapped_src = inline_remap_temp(&tempmap, &next_temp, src->source1);
                        if (mapped_src == -2){
                            free(mov);
                            oom = 1;
                            break;
                        }
                        mov->source1 = mapped_src;
                        mov->is_int = src->is_int;
                        mov->is_bool = src->is_bool;
                        if (!inline_push(&list, &list_count, &list_capacity, mov)){
                            free(mov);
                            oom = 1;
                            break;
                        }
                    }
                    IrInstruction *jump = inline_make_instr(IR_JUMP);
                    if (!jump){
                        oom = 1;
                        break;
                    }
                    jump->label = label_exit;
                    if (!inline_push(&list, &list_count, &list_capacity, jump)){
                        free(jump);
                        oom = 1;
                        break;
                    }
                    continue;
                }
                if (src->op == IR_LOAD && param_substituted){
                    int substituted = 0;
                    int subst_arg = -1;
                    for (size_t pi = 0; pi < callee->parameter_count; pi++){
                        if (param_substituted[pi] && callee->parameter_ids[pi] == src->variable_id){
                            substituted = 1;
                            subst_arg = call_args[pi];
                            break;
                        }
                    }
                    if (substituted){
                        IrInstruction *mov = inline_make_instr(IR_MOV);
                        if (!mov){
                            oom = 1;
                            break;
                        }
                        int mapped_dest = inline_remap_temp(&tempmap, &next_temp, src->destination);
                        if (mapped_dest == -2){
                            free(mov);
                            oom = 1;
                            break;
                        }
                        mov->destination = mapped_dest;
                        mov->source1 = subst_arg;
                        mov->is_int = src->is_int;
                        mov->is_bool = src->is_bool;
                        if (!inline_push(&list, &list_count, &list_capacity, mov)){
                            free(mov);
                            oom = 1;
                            break;
                        }
                        continue;
                    }
                }
                IrInstruction *clone = clone_instruction(src);
                if (!clone){
                    oom = 1;
                    break;
                }
                if (clone->destination >= 0){
                    int mapped = inline_remap_temp(&tempmap, &next_temp, clone->destination);
                    if (mapped == -2){ free(clone->name); free(clone->arguments); free(clone->argument_sizes); free(clone->argument_classes); free(clone); oom = 1; break; }
                    clone->destination = mapped;
                }
                if (clone->source1 >= 0 && src->op != IR_CONST){
                    int mapped = inline_remap_temp(&tempmap, &next_temp, clone->source1);
                    if (mapped == -2){ free(clone->name); free(clone->arguments); free(clone->argument_sizes); free(clone->argument_classes); free(clone); oom = 1; break; }
                    clone->source1 = mapped;
                }
                if ((src->op == IR_BINARY || src->op == IR_STORE_MEM) && clone->source2 >= 0){
                    int mapped = inline_remap_temp(&tempmap, &next_temp, clone->source2);
                    if (mapped == -2){ free(clone->name); free(clone->arguments); free(clone->argument_sizes); free(clone->argument_classes); free(clone); oom = 1; break; }
                    clone->source2 = mapped;
                }
                if (clone->variable_id >= 0 && (src->op == IR_LOAD || src->op == IR_STORE || src->op == IR_DECLARE || src->op == IR_ADDR)){
                    int is_new = 0;
                    int mapped_var = idmap_get(&varmap, clone->variable_id, &is_new);
                    if (is_new){
                        mapped_var = next_var++;
                        if (!idmap_put(&varmap, clone->variable_id, mapped_var)){
                            free(clone->name); free(clone->arguments); free(clone->argument_sizes); free(clone->argument_classes); free(clone);
                            oom = 1;
                            break;
                        }
                    }
                    clone->variable_id = mapped_var;
                }
                if (src->op == IR_LABEL || src->op == IR_JUMP || src->op == IR_BRANCH){
                    int is_new = 0;
                    int mapped_label = idmap_get(&labelmap, clone->label, &is_new);
                    if (is_new){
                        mapped_label = next_label++;
                        if (!idmap_put(&labelmap, clone->label, mapped_label)){
                            free(clone->name); free(clone->arguments); free(clone->argument_sizes); free(clone->argument_classes); free(clone);
                            oom = 1;
                            break;
                        }
                    }
                    clone->label = mapped_label;
                }
                for (size_t a = 0; a < clone->argument_count; a++){
                    int mapped = inline_remap_temp(&tempmap, &next_temp, clone->arguments[a]);
                    if (mapped == -2){
                        free(clone->name); free(clone->arguments); free(clone->argument_sizes); free(clone->argument_classes); free(clone);
                        oom = 1;
                        break;
                    }
                    clone->arguments[a] = mapped;
                }
                if (oom)
                    break;
                if (!inline_push(&list, &list_count, &list_capacity, clone)){
                    free(clone->name); free(clone->arguments); free(clone->argument_sizes); free(clone->argument_classes); free(clone);
                    oom = 1;
                    break;
                }
            }
            if (!oom){
                IrInstruction *exit_label = inline_make_instr(IR_LABEL);
                if (!exit_label)
                    oom = 1;
                else {
                    exit_label->label = label_exit;
                    if (!inline_push(&list, &list_count, &list_capacity, exit_label))
                        oom = 1;
                }
            }
            free(param_substituted);
            idmap_free(&tempmap);
            idmap_free(&labelmap);
            idmap_free(&varmap);
            free(call_args);
            if (oom){
                inline_free_list(list, list_count);
                return IR_OPT_OUT_OF_MEMORY;
            }
            /* Splice: caller[0..site) + list + caller(site+1..). */
            size_t old_count = caller->instruction_count;
            IrInstruction *next = malloc((old_count - 1 + list_count) * sizeof(*next));
            if (!next){
                inline_free_list(list, list_count);
                return IR_OPT_OUT_OF_MEMORY;
            }
            memcpy(next, caller->instructions, site * sizeof(*next));
            free(caller->instructions[site].name);
            free(caller->instructions[site].arguments);
            free(caller->instructions[site].argument_sizes);
            free(caller->instructions[site].argument_classes);
            for (size_t i = 0; i < list_count; i++){
                next[site + i] = *list[i];
                free(list[i]);
            }
            free(list);
            memcpy(next + site + list_count, caller->instructions + site + 1,
                   (old_count - site - 1) * sizeof(*next));
            free(caller->instructions);
            caller->instructions = next;
            caller->instruction_count = old_count - 1 + list_count;
            inlined_here++;
            progress = 1;
        }
    }
    return IR_OPT_OK;
}

IrOptStatus ir_optimize_module(const IrModule *input, const IrOptOptions *options, IrModule **result){
    if (result)
        *result = NULL;
    if (!input || !result)
        return IR_OPT_INVALID_MODULE;
    IrOptStatus status = validate_as_opt(input);
    if (status != IR_OPT_OK)
        return status;
    IrModule *copy = clone_module(input);
    if (!copy)
        return IR_OPT_OUT_OF_MEMORY;
    IrOptOptions defaults = ir_opt_default_options();
    const IrOptOptions *active = options ? options : &defaults;
    for (size_t i = 0; i < copy->function_count && status == IR_OPT_OK; i++)
        status = optimize_function_inplace(&copy->functions[i], active);
    if (status == IR_OPT_OK)
        status = validate_as_opt(copy);
    if (status != IR_OPT_OK){
        ir_module_free(copy);
        return status;
    }
    *result = copy;
    return IR_OPT_OK;
}
IrOptStatus ir_optimize_function(const IrFunction *input, const IrOptOptions *options, IrFunction **result){
    if (result)
        *result = NULL;
    if (!input || !result)
        return IR_OPT_INVALID_MODULE;
    IrFunction *copy = clone_function(input);
    if (!copy)
        return IR_OPT_OUT_OF_MEMORY;
    /* A standalone function may reference its lexical parent/captures,
     * which a one-function wrapper module cannot validate; the module
     * API performs full validation. */
    IrOptOptions defaults = ir_opt_default_options();
    const IrOptOptions *active = options ? options : &defaults;
    IrOptStatus status = optimize_function_inplace(copy, active);
    if (status != IR_OPT_OK){
        free_function_contents(copy);
        free(copy);
        return status;
    }
    *result = copy;
    return IR_OPT_OK;
}
const char *ir_opt_status_string(IrOptStatus status){
    switch (status){
    case IR_OPT_OK: return "ok";
    case IR_OPT_INVALID_MODULE: return "invalid module";
    case IR_OPT_INVALID_IR: return "invalid IR";
    case IR_OPT_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}


/* Loop-invariant constant hoisting at IR level: IR_CONST
 * definitions inside a loop whose uses are all inside the loop
 * move to just before the loop header label. Constants are
 * pure and single-assignment in IR, so this is safe wherever
 * the loop preheader dominates the uses (structured loops
 * from our lowering always enter through the fallthrough).
 * Guarded to call-free, small functions: hoisting lengthens
 * constant lifetimes, and in call-heavy functions the extra
 * pressure can exhaust the selector's scratch registers. */
typedef struct {
    size_t header_index;
    size_t back_index;
} IrLoopRange;
static int ir_loop_compare(const void *a, const void *b){
    const IrLoopRange *la = a;
    const IrLoopRange *lb = b;
    if (la->header_index != lb->header_index)
        return la->header_index > lb->header_index ? -1 : 1;
    return la->back_index < lb->back_index ? -1 : la->back_index > lb->back_index;
}
static int ir_is_pure_hoistable(const IrInstruction *in){
    switch (in->op){
    case IR_CONST:
    case IR_MOV:
    case IR_CAST:
    case IR_TRUNC:
    case IR_TRUNC32:
        return 1;
    case IR_UNARY:
        return in->unary_op == UNARY_NEGATIVE || in->unary_op == UNARY_NOT || in->unary_op == UNARY_POSITIVE;
    case IR_BINARY:
        return in->binary_op == BINARY_ADD || in->binary_op == BINARY_SUB ||
               in->binary_op == BINARY_MUL || in->binary_op == BINARY_EQ ||
               in->binary_op == BINARY_NE || in->binary_op == BINARY_LT || in->binary_op == BINARY_LE ||
               in->binary_op == BINARY_GT || in->binary_op == BINARY_GE;
    default:
        return 0;
    }
}
static int ir_temp_defined_in_range(const IrFunction *function, int temp, size_t lo, size_t hi){
    for (size_t i = lo; i <= hi && i < function->instruction_count; i++){
        if (function->instructions[i].destination == temp)
            return 1;
    }
    return 0;
}
static int ir_temp_in_set(const int *set, size_t count, int temp){
    for (size_t i = 0; i < count; i++){
        if (set[i] == temp)
            return 1;
    }
    return 0;
}
static IrOptStatus ir_hoist_constants_function(IrFunction *function){
    /* Hoisting lengthens lifetimes; in call-heavy functions
     * the extra pressure can exhaust selector scratch
     * registers, so only hoist in call-free small functions.
     * R11/XMM15 are reserved scratch registers, which covers
     * most remaining pressure. */
    if (function->instruction_count > 160)
        return IR_OPT_OK;
    for (size_t i = 0; i < function->instruction_count; i++){
        if (function->instructions[i].op == IR_CALL || function->instructions[i].op == IR_INDIRECT_CALL)
            return IR_OPT_OK;
    }
    IrLoopRange *loops = NULL;
    size_t loop_count = 0;
    size_t loop_capacity = 0;
    for (size_t i = 0; i < function->instruction_count; i++){
        const IrInstruction *in = &function->instructions[i];
        int target_label = -1;
        if (in->op == IR_JUMP)
            target_label = in->label;
        else if (in->op == IR_BRANCH)
            target_label = in->label;
        else
            continue;
        size_t header_index = 0;
        int found = 0;
        for (size_t j = 0; j < i; j++){
            if (function->instructions[j].op == IR_LABEL &&
                function->instructions[j].label == target_label){
                header_index = j;
                found = 1;
                break;
            }
        }
        if (!found)
            continue;
        if (loop_count == loop_capacity){
            size_t next = loop_capacity ? loop_capacity * 2 : 8;
            IrLoopRange *grown = realloc(loops, next * sizeof(*grown));
            if (!grown){
                free(loops);
                return IR_OPT_OUT_OF_MEMORY;
            }
            loops = grown;
            loop_capacity = next;
        }
        loops[loop_count].header_index = header_index;
        loops[loop_count].back_index = i;
        loop_count++;
    }
    if (loop_count > 1)
        qsort(loops, loop_count, sizeof(*loops), ir_loop_compare);
    for (size_t li = 0; li < loop_count; li++){
        size_t header = loops[li].header_index;
        size_t back = loops[li].back_index;
        size_t *indices = NULL;
        size_t count = 0;
        size_t capacity = 0;
        int *invariant = NULL;
        size_t invariant_count = 0;
        size_t invariant_capacity = 0;
        int oom = 0;
        /* Fixpoint: repeatedly collect pure ops whose sources are
         * already invariant (defined outside the loop or hoisted
         * in an earlier round), up to 12 hoisted per loop. */
        int changed = 1;
        while (changed && !oom && count < 12){
            changed = 0;
            for (size_t i = header + 1; i <= back && !oom && count < 12; i++){
                IrInstruction *in = &function->instructions[i];
                if (in->destination == 0 || in->destination < 0)
                    continue;
                int already = 0;
                for (size_t k = 0; k < count; k++){
                    if (indices[k] == i)
                        already = 1;
                }
                if (already)
                    continue;
                if (!ir_is_pure_hoistable(in))
                    continue;
                /* IR temps are not always single-assignment: a
                 * temp id may be reused for another value later
                 * in the loop. Only hoist destinations defined
                 * exactly once in the whole function. */
                int def_count = 0;
                for (size_t j = 0; j < function->instruction_count; j++){
                    if (function->instructions[j].destination == in->destination)
                        def_count++;
                }
                if (def_count != 1)
                    continue;
                int sources_ok = 1;
                int sources[2] = {in->source1, in->source2};
                int source_count = (in->op == IR_CONST) ? 0 :
                    (in->op == IR_BINARY && in->binary_op != BINARY_NE) ? 2 : 1;
                if (in->op == IR_BINARY)
                    source_count = 2;
                if (in->op == IR_MOV || in->op == IR_CAST || in->op == IR_TRUNC || in->op == IR_TRUNC32 || in->op == IR_UNARY)
                    source_count = 1;
                for (int si = 0; si < source_count; si++){
                    int src = sources[si];
                    if (src < 0)
                        continue;
                    if (ir_temp_in_set(invariant, invariant_count, src))
                        continue;
                    if (ir_temp_defined_in_range(function, src, header, back)){
                        sources_ok = 0;
                        break;
                    }
                    int defined_before = 0;
                    int src_defs = 0;
                    for (size_t j = 0; j < function->instruction_count; j++){
                        if (function->instructions[j].destination != src)
                            continue;
                        src_defs++;
                        if (j < header)
                            defined_before = 1;
                    }
                    if (!defined_before || src_defs != 1){
                        sources_ok = 0;
                        break;
                    }
                }
                if (!sources_ok)
                    continue;
                if (count == capacity){
                    size_t next = capacity ? capacity * 2 : 8;
                    size_t *grown = realloc(indices, next * sizeof(*grown));
                    if (!grown){
                        oom = 1;
                        break;
                    }
                    indices = grown;
                    capacity = next;
                }
                indices[count++] = i;
                changed = 1;
                if (invariant_count == invariant_capacity){
                    size_t next = invariant_capacity ? invariant_capacity * 2 : 16;
                    int *grown = realloc(invariant, next * sizeof(*grown));
                    if (!grown){
                        oom = 1;
                        break;
                    }
                    invariant = grown;
                    invariant_capacity = next;
                }
                invariant[invariant_count++] = in->destination;
            }
        }
        free(invariant);
        if (oom){
            free(indices);
            free(loops);
            return IR_OPT_OUT_OF_MEMORY;
        }
        if (!count){
            free(indices);
            continue;
        }
        IrInstruction *moved = malloc(count * sizeof(*moved));
        if (!moved){
            free(indices);
            free(loops);
            return IR_OPT_OUT_OF_MEMORY;
        }
        for (size_t k = 0; k < count; k++)
            moved[k] = function->instructions[indices[k]];
        for (size_t k = count; k > 0; k--){
            size_t at = indices[k - 1];
            memmove(&function->instructions[at], &function->instructions[at + 1],
                    (function->instruction_count - at - 1) * sizeof(*function->instructions));
            function->instruction_count--;
        }
        memmove(&function->instructions[header + count], &function->instructions[header],
                (function->instruction_count - header) * sizeof(*function->instructions));
        memcpy(&function->instructions[header], moved, count * sizeof(*moved));
        function->instruction_count += count;
        free(moved);
        free(indices);
    }
    free(loops);
    return IR_OPT_OK;
}
IrOptStatus ir_hoist_constants(IrModule *module){
    if (!module)
        return IR_OPT_INVALID_MODULE;
    for (size_t i = 0; i < module->function_count; i++){
        IrOptStatus status = ir_hoist_constants_function(&module->functions[i]);
        if (status != IR_OPT_OK)
            return status;
    }
    return IR_OPT_OK;
}
