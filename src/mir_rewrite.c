/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mir_rewrite.h"
#include "mir_liveness.h"
#include "mir_validate.h"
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
static MirAllocatedOperand operand_register(int physical, int vreg, MirValueKind kind){
    MirAllocatedOperand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = MIR_OPERAND_REGISTER;
    operand.physical_register = physical;
    operand.spill_slot = -1;
    operand.virtual_register = vreg;
    operand.value_kind = kind;
    return operand;
}
static MirAllocatedOperand operand_spill(int slot, int vreg, MirValueKind kind){
    MirAllocatedOperand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = MIR_OPERAND_SPILL;
    operand.physical_register = -1;
    operand.spill_slot = slot;
    operand.virtual_register = vreg;
    operand.value_kind = kind;
    return operand;
}
static MirAllocatedOperand operand_none(void){
    MirAllocatedOperand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = MIR_OPERAND_REGISTER;
    operand.physical_register = -1;
    operand.spill_slot = -1;
    operand.virtual_register = -1;
    operand.value_kind = MIR_VALUE_FLOAT;
    return operand;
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
    case MIR_INDIRECT_CALL:
    case MIR_STR_ADDR:
        return 1;
    default:
        return 0;
    }
}
static size_t instruction_use_count(const MirInstruction *instruction){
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
        return 1;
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
        return 2;
    case MIR_CALL:
        return instruction->argument_count;
    case MIR_INDIRECT_CALL:
        return instruction->argument_count + 1;
    default:
        return 0;
    }
}
static int instruction_use_at(const MirInstruction *instruction, size_t index){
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
        return instruction->source1;
    case MIR_CALL:
        return instruction->arguments[index];
    case MIR_INDIRECT_CALL:
        return index == 0 ? instruction->source1 : instruction->arguments[index - 1];
    default:
        return index == 0 ? instruction->source1 : instruction->source2;
    }
}
static int alloc_op_for(MirOp op){
    switch (op){
    case MIR_CONST_INT: return MIR_ALLOC_CONST_INT;
    case MIR_CONST_FLOAT: return MIR_ALLOC_CONST_FLOAT;
    case MIR_MOV: return MIR_ALLOC_MOV;
    case MIR_LOAD: return MIR_ALLOC_LOAD;
    case MIR_STORE: return MIR_ALLOC_STORE;
    case MIR_NEG: return MIR_ALLOC_NEG;
    case MIR_NOT: return MIR_ALLOC_NOT;
    case MIR_ADD: return MIR_ALLOC_ADD;
    case MIR_SUB: return MIR_ALLOC_SUB;
    case MIR_MUL: return MIR_ALLOC_MUL;
    case MIR_DIV: return MIR_ALLOC_DIV;
    case MIR_MOD: return MIR_ALLOC_MOD;
    case MIR_POW: return MIR_ALLOC_POW;
    case MIR_CMP: return MIR_ALLOC_CMP;
    case MIR_AND: return MIR_ALLOC_AND;
    case MIR_OR: return MIR_ALLOC_OR;
    case MIR_FTOI: return MIR_ALLOC_FTOI;
    case MIR_ITOF: return MIR_ALLOC_ITOF;
    case MIR_BTOI: return MIR_ALLOC_BTOI;
    case MIR_ITOB: return MIR_ALLOC_ITOB;
    case MIR_TRUNC32: return MIR_ALLOC_TRUNC32;
    case MIR_TRUNC: return MIR_ALLOC_TRUNC;
    case MIR_ADDR: return MIR_ALLOC_ADDR;
    case MIR_LOAD_MEM: return MIR_ALLOC_LOAD_MEM;
    case MIR_STORE_MEM: return MIR_ALLOC_STORE_MEM;
    case MIR_CALL: return MIR_ALLOC_CALL;
    case MIR_FUNC_ADDR: return MIR_ALLOC_FUNC_ADDR;
    case MIR_STR_ADDR: return MIR_ALLOC_STR_ADDR;
    case MIR_INDIRECT_CALL: return MIR_ALLOC_INDIRECT_CALL;
    case MIR_JUMP: return MIR_ALLOC_JUMP;
    case MIR_BRANCH: return MIR_ALLOC_BRANCH;
    case MIR_RETURN: return MIR_ALLOC_RETURN;
    default: return -1;
    }
}
static const MirVRegAssignment *find_assignment(const MirFunctionAllocation *function, int vreg){
    size_t low = 0;
    size_t high = function->assignment_count;
    while (low < high){
        size_t mid = low + (high - low) / 2;
        if (function->assignments[mid].vreg == vreg)
            return &function->assignments[mid];
        if (function->assignments[mid].vreg < vreg)
            low = mid + 1;
        else
            high = mid;
    }
    return NULL;
}
static int set_contains(const MirRegisterSet *set, int vreg){
    size_t low = 0;
    size_t high = set->register_count;
    while (low < high){
        size_t mid = low + (high - low) / 2;
        if (set->registers[mid] == vreg)
            return 1;
        if (set->registers[mid] < vreg)
            low = mid + 1;
        else
            high = mid;
    }
    return 0;
}
static int physical_is_excluded(const int *excluded, size_t count, int physical){
    for (size_t i = 0; i < count; i++){
        if (excluded[i] == physical)
            return 1;
    }
    return 0;
}
static int choose_temp(const MirRegisterPool *pool, const MirFunctionAllocation *function, const MirRegisterSet *live_before, const MirRegisterSet *live_after, MirValueKind kind, const int *excluded, size_t excluded_count){
    if (kind == MIR_VALUE_BOOL)
        kind = MIR_VALUE_INT;
    for (size_t p = 0; p < pool->register_count; p++){
        int physical = pool->registers[p].id;
        if (pool->registers[p].kind != kind)
            continue;
        if (physical_is_excluded(excluded, excluded_count, physical))
            continue;
        int conflict = 0;
        for (size_t a = 0; a < function->assignment_count; a++){
            const MirVRegAssignment *assignment = &function->assignments[a];
            if (assignment->location != MIR_LOCATION_REGISTER || assignment->physical_register != physical)
                continue;
            if (set_contains(live_before, assignment->vreg) || set_contains(live_after, assignment->vreg)){
                conflict = 1;
                break;
            }
        }
        if (!conflict)
            return physical;
    }
    return -1;
}
/* A spilled destination's temp only has to avoid registers whose
 * assigned values are still needed after this instruction; registers
 * read by this instruction are consumed before the result is written. */
static int choose_dest_temp(const MirRegisterPool *pool, const MirFunctionAllocation *function, const MirRegisterSet *live_after, MirValueKind kind, const int *excluded, size_t excluded_count){
    if (kind == MIR_VALUE_BOOL)
        kind = MIR_VALUE_INT;
    for (size_t p = 0; p < pool->register_count; p++){
        int physical = pool->registers[p].id;
        if (pool->registers[p].kind != kind)
            continue;
        if (physical_is_excluded(excluded, excluded_count, physical))
            continue;
        int conflict = 0;
        for (size_t a = 0; a < function->assignment_count; a++){
            const MirVRegAssignment *assignment = &function->assignments[a];
            if (assignment->location != MIR_LOCATION_REGISTER || assignment->physical_register != physical)
                continue;
            if (set_contains(live_after, assignment->vreg)){
                conflict = 1;
                break;
            }
        }
        if (!conflict)
            return physical;
    }
    return -1;
}
static MirRewriteStatus append_instruction(MirAllocatedBlock *block, const MirAllocatedInstruction *instruction){
    if (block->instruction_count == SIZE_MAX / sizeof(*block->instructions))
        return MIR_REWRITE_OUT_OF_MEMORY;
    MirAllocatedInstruction *next = realloc(block->instructions, (block->instruction_count + 1) * sizeof(*next));
    if (!next)
        return MIR_REWRITE_OUT_OF_MEMORY;
    block->instructions = next;
    block->instructions[block->instruction_count++] = *instruction;
    return MIR_REWRITE_OK;
}
static void allocated_instruction_dispose(MirAllocatedInstruction *instruction){
    free(instruction->name);
    free(instruction->arguments);
    free(instruction->argument_sizes);
    free(instruction->argument_classes);
}
typedef struct {
    int vreg;
    int physical;
    int spill_slot;
    MirValueKind kind;
} SourceTemp;
static MirRewriteStatus rewrite_function(const MirFunction *function, const MirFunctionLiveness *live, const MirFunctionAllocation *allocation, const MirRegisterPool *pool, MirAllocatedFunction *out){
    memset(out, 0, sizeof(*out));
    out->id = function->id;
    out->lexical_parent_id = function->lexical_parent_id;
    out->return_kind = function->return_kind;
    out->return_size = function->return_size;
    out->return_is_aggregate = function->return_is_aggregate;
    out->name = copy_string(function->name);
    if (function->name && !out->name)
        return MIR_REWRITE_OUT_OF_MEMORY;
    MirRewriteStatus status = MIR_REWRITE_OK;
    if (function->parameter_count){
        out->parameters = calloc(function->parameter_count, sizeof(*out->parameters));
        if (!out->parameters)
            return MIR_REWRITE_OUT_OF_MEMORY;
        out->parameter_count = function->parameter_count;
        for (size_t i = 0; i < function->parameter_count && status == MIR_REWRITE_OK; i++){
            MirAllocatedParameter *param = &out->parameters[i];
            const MirVRegAssignment *assignment = find_assignment(allocation, function->parameters[i].vreg);
            if (!assignment){
                status = MIR_REWRITE_INVALID_ALLOCATION;
                break;
            }
            param->vreg = function->parameters[i].vreg;
            param->variable_id = function->parameters[i].variable_id;
            param->kind = function->parameters[i].kind;
            param->size_bytes = function->parameters[i].size_bytes;
            param->is_aggregate = function->parameters[i].is_aggregate;
            param->name = copy_string(function->parameters[i].name);
            if (function->parameters[i].name && !param->name)
                status = MIR_REWRITE_OUT_OF_MEMORY;
            if (assignment->location == MIR_LOCATION_REGISTER)
                param->location = operand_register(assignment->physical_register, assignment->vreg, assignment->kind);
            else
                param->location = operand_spill(assignment->spill_slot, assignment->vreg, assignment->kind);
        }
        if (status != MIR_REWRITE_OK)
            return status;
    }
    if (function->capture_count){
        out->captures = malloc(function->capture_count * sizeof(*out->captures));
        if (!out->captures)
            return MIR_REWRITE_OUT_OF_MEMORY;
        memcpy(out->captures, function->captures, function->capture_count * sizeof(*out->captures));
        out->capture_count = function->capture_count;
    }
    if (function->slot_count){
        out->slots = calloc(function->slot_count, sizeof(*out->slots));
        if (!out->slots)
            return MIR_REWRITE_OUT_OF_MEMORY;
        out->slot_count = function->slot_count;
        for (size_t i = 0; i < function->slot_count && status == MIR_REWRITE_OK; i++){
            out->slots[i] = function->slots[i];
            out->slots[i].name = copy_string(function->slots[i].name);
            if (function->slots[i].name && !out->slots[i].name)
                status = MIR_REWRITE_OUT_OF_MEMORY;
        }
        if (status != MIR_REWRITE_OK)
            return status;
    }
    if (function->block_count){
        out->blocks = calloc(function->block_count, sizeof(*out->blocks));
        if (!out->blocks)
            return MIR_REWRITE_OUT_OF_MEMORY;
        out->block_count = function->block_count;
    }
    for (size_t b = 0; b < function->block_count && status == MIR_REWRITE_OK; b++){
        const MirBasicBlock *block = &function->blocks[b];
        const MirBlockLiveness *block_live = &live->blocks[b];
        MirAllocatedBlock *out_block = &out->blocks[b];
        out_block->id = block->id;
        out_block->immediate_dominator = block->immediate_dominator;
        out_block->has_return = block->has_return;
        out_block->reachable = block->reachable;
        for (size_t i = 0; i < block->instruction_count && status == MIR_REWRITE_OK; i++){
            const MirInstruction *instruction = &block->instructions[i];
            const MirInstructionLiveness *instruction_live = &block_live->instructions[i];
            int alloc_op = alloc_op_for(instruction->op);
            if (alloc_op < 0){
                status = MIR_REWRITE_INVALID_MIR;
                break;
            }
            size_t use_count = instruction_use_count(instruction);
            SourceTemp *temps = use_count ? calloc(use_count, sizeof(*temps)) : NULL;
            size_t temp_count = 0;
            int *excluded = NULL;
            size_t excluded_count = 0;
            if (use_count && !temps)
                status = MIR_REWRITE_OUT_OF_MEMORY;
            if (status == MIR_REWRITE_OK && use_count){
                excluded = malloc(use_count * sizeof(*excluded));
                if (!excluded)
                    status = MIR_REWRITE_OUT_OF_MEMORY;
            }
            const MirVRegAssignment *dest_assignment = NULL;
            int dest_assigned_physical = -1;
            if (status == MIR_REWRITE_OK && is_definition_op(instruction->op)){
                dest_assignment = find_assignment(allocation, instruction->destination);
                if (!dest_assignment){
                    fprintf(stderr, "NOASSIGN dest vreg=%d op=%d\n", instruction->destination, (int)instruction->op);
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                }
                else if (dest_assignment->location == MIR_LOCATION_REGISTER)
                    dest_assigned_physical = dest_assignment->physical_register;
            }
            for (size_t u = 0; u < use_count && status == MIR_REWRITE_OK; u++){
                int vreg = instruction_use_at(instruction, u);
                const MirVRegAssignment *assignment = find_assignment(allocation, vreg);
                if (!assignment){
                    fprintf(stderr, "NOASSIGN use vreg=%d op=%d\n", vreg, (int)instruction->op);
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                    break;
                }
                if (assignment->location == MIR_LOCATION_REGISTER){
                    excluded[excluded_count++] = assignment->physical_register;
                } else {
                    int seen = 0;
                    for (size_t t = 0; t < temp_count; t++){
                        if (temps[t].vreg == vreg)
                            seen = 1;
                    }
                    if (seen)
                        continue;
                    /* The destination's own register is a valid temp
                     * for the first spilled source: the instruction
                     * reads its sources before writing its result. */
                    int physical = -1;
                    if (!temp_count && dest_assigned_physical >= 0 && (int)dest_assignment->kind == (int)assignment->kind){
                        physical = dest_assigned_physical;
                    } else {
                        size_t scratch_excluded_count = excluded_count + temp_count + (dest_assigned_physical >= 0 ? 1 : 0);
                        int *scratch_excluded = scratch_excluded_count ? malloc(scratch_excluded_count * sizeof(*scratch_excluded)) : NULL;
                        if (scratch_excluded_count && !scratch_excluded){
                            status = MIR_REWRITE_OUT_OF_MEMORY;
                            break;
                        }
                        for (size_t e = 0; e < excluded_count; e++)
                            scratch_excluded[e] = excluded[e];
                        for (size_t t = 0; t < temp_count; t++)
                            scratch_excluded[excluded_count + t] = temps[t].physical;
                        if (dest_assigned_physical >= 0)
                            scratch_excluded[excluded_count + temp_count] = dest_assigned_physical;
                        physical = choose_temp(pool, allocation, &instruction_live->live_before, &instruction_live->live_after, assignment->kind, scratch_excluded, scratch_excluded_count);
                        free(scratch_excluded);
                    }
                    if (physical < 0){
                        status = MIR_REWRITE_NO_TEMP_REGISTER;
                        break;
                    }
                    temps[temp_count].vreg = vreg;
                    temps[temp_count].physical = physical;
                    temps[temp_count].spill_slot = assignment->spill_slot;
                    temps[temp_count].kind = assignment->kind;
                    temp_count++;
                }
            }
            int dest_physical = -1;
            if (status == MIR_REWRITE_OK && is_definition_op(instruction->op)){
                if (!dest_assignment)
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                else if (dest_assignment->location == MIR_LOCATION_REGISTER)
                    dest_physical = dest_assignment->physical_register;
                else if (temp_count)
                    dest_physical = temps[0].physical;
                else {
                    dest_physical = choose_dest_temp(pool, allocation, &instruction_live->live_after, dest_assignment->kind, NULL, 0);
                    if (dest_physical < 0){
                        status = MIR_REWRITE_NO_TEMP_REGISTER;
                    }
                }
            }
            MirAllocatedInstruction rebuilt;
            memset(&rebuilt, 0, sizeof(rebuilt));
            rebuilt.op = (MirAllocOp)alloc_op;
            rebuilt.line = instruction->line;
            rebuilt.column = instruction->column;
            rebuilt.destination = operand_none();
            rebuilt.source1 = operand_none();
            rebuilt.source2 = operand_none();
            rebuilt.int_value = instruction->int_value;
            rebuilt.known_nonneg = instruction->known_nonneg;
            rebuilt.float_value = instruction->float_value;
            rebuilt.slot_id = instruction->slot_id;
            rebuilt.label_id = instruction->label_id;
            rebuilt.function_id = instruction->function_id;
            rebuilt.binary_op = instruction->binary_op;
            rebuilt.kind = instruction->kind;
            if (status == MIR_REWRITE_OK){
                for (size_t t = 0; t < temp_count && status == MIR_REWRITE_OK; t++){
                    MirAllocatedInstruction reload;
                    memset(&reload, 0, sizeof(reload));
                    reload.op = MIR_ALLOC_RELOAD;
                    reload.line = instruction->line;
                    reload.column = instruction->column;
                    reload.destination = operand_register(temps[t].physical, temps[t].vreg, temps[t].kind);
                    reload.source1 = operand_spill(temps[t].spill_slot, temps[t].vreg, temps[t].kind);
                    reload.source2 = operand_none();
                    reload.slot_id = -1;
                    reload.label_id = -1;
                    reload.function_id = -1;
                    reload.kind = temps[t].kind;
                    status = append_instruction(out_block, &reload);
                }
            }
            if (status == MIR_REWRITE_OK && (instruction->op == MIR_CALL || instruction->op == MIR_INDIRECT_CALL)){
                rebuilt.return_size = instruction->return_size;
                rebuilt.return_classes[0] = instruction->return_classes[0];
                rebuilt.return_classes[1] = instruction->return_classes[1];
                rebuilt.return_memory = instruction->return_memory;
                if (instruction->argument_sizes){
                    rebuilt.argument_sizes = malloc(instruction->argument_count * sizeof(*rebuilt.argument_sizes));
                    rebuilt.argument_classes = malloc(instruction->argument_count * 2 * sizeof(*rebuilt.argument_classes));
                    if (!rebuilt.argument_sizes || !rebuilt.argument_classes)
                        status = MIR_REWRITE_OUT_OF_MEMORY;
                    else {
                        memcpy(rebuilt.argument_sizes, instruction->argument_sizes, instruction->argument_count * sizeof(*rebuilt.argument_sizes));
                        memcpy(rebuilt.argument_classes, instruction->argument_classes, instruction->argument_count * 2 * sizeof(*rebuilt.argument_classes));
                    }
                }
            }
            if (status == MIR_REWRITE_OK){
                rebuilt.name = copy_string(instruction->name);
                if (instruction->name && !rebuilt.name)
                    status = MIR_REWRITE_OUT_OF_MEMORY;
            }
            if (status == MIR_REWRITE_OK && is_definition_op(instruction->op))
                rebuilt.destination = operand_register(dest_physical, instruction->destination, dest_assignment->kind);
            for (size_t u = 0; u < use_count && status == MIR_REWRITE_OK; u++){
                int vreg = instruction_use_at(instruction, u);
                const MirVRegAssignment *assignment = find_assignment(allocation, vreg);
                MirAllocatedOperand operand;
                if (assignment->location == MIR_LOCATION_REGISTER){
                    operand = operand_register(assignment->physical_register, vreg, assignment->kind);
                } else {
                    int physical = -1;
                    for (size_t t = 0; t < temp_count; t++){
                        if (temps[t].vreg == vreg)
                            physical = temps[t].physical;
                    }
                    operand = operand_register(physical, vreg, assignment->kind);
                }
                if (instruction->op == MIR_INDIRECT_CALL && u == 0){
                    rebuilt.source1 = operand;
                } else if (instruction->op == MIR_CALL || instruction->op == MIR_INDIRECT_CALL){
                    rebuilt.arguments = realloc(rebuilt.arguments, (rebuilt.argument_count + 1) * sizeof(*rebuilt.arguments));
                    if (!rebuilt.arguments){
                        status = MIR_REWRITE_OUT_OF_MEMORY;
                        break;
                    }
                    rebuilt.arguments[rebuilt.argument_count++] = operand;
                } else if (u == 0) {
                    rebuilt.source1 = operand;
                } else {
                    rebuilt.source2 = operand;
                }
            }
            if (status == MIR_REWRITE_OK)
                status = append_instruction(out_block, &rebuilt);
            else
                allocated_instruction_dispose(&rebuilt);
            if (status == MIR_REWRITE_OK && dest_assignment && dest_assignment->location == MIR_LOCATION_SPILL){
                MirAllocatedInstruction store;
                memset(&store, 0, sizeof(store));
                store.op = MIR_ALLOC_SPILL_STORE;
                store.line = instruction->line;
                store.column = instruction->column;
                store.destination = operand_spill(dest_assignment->spill_slot, instruction->destination, dest_assignment->kind);
                store.source1 = operand_register(dest_physical, instruction->destination, dest_assignment->kind);
                store.source2 = operand_none();
                store.slot_id = -1;
                store.label_id = -1;
                store.function_id = -1;
                store.kind = dest_assignment->kind;
                status = append_instruction(out_block, &store);
            }
            free(temps);
            free(excluded);
        }
    }
    if (status != MIR_REWRITE_OK)
        return status;
    size_t position = 0;
    for (size_t b = 0; b < out->block_count; b++){
        MirAllocatedBlock *block = &out->blocks[b];
        block->start_index = position;
        position += block->instruction_count;
        block->end_index = position;
        if (!block->instruction_count)
            return MIR_REWRITE_INVALID_MIR;
        const MirAllocatedInstruction *terminator = &block->instructions[block->instruction_count - 1];
        int successors[2];
        size_t count = 0;
        if (terminator->op == MIR_ALLOC_JUMP){
            successors[count++] = terminator->label_id;
        } else if (terminator->op == MIR_ALLOC_BRANCH){
            successors[count++] = terminator->label_id;
            if ((int)b + 1 != terminator->label_id)
                successors[count++] = (int)b + 1;
        } else if (terminator->op != MIR_ALLOC_RETURN){
            return MIR_REWRITE_INVALID_MIR;
        }
        if (count){
            block->successor_ids = malloc(count * sizeof(*block->successor_ids));
            if (!block->successor_ids)
                return MIR_REWRITE_OUT_OF_MEMORY;
            memcpy(block->successor_ids, successors, count * sizeof(*successors));
            block->successor_count = count;
        }
    }
    for (size_t b = 0; b < out->block_count; b++){
        MirAllocatedBlock *block = &out->blocks[b];
        for (size_t s = 0; s < block->successor_count; s++){
            int target = block->successor_ids[s];
            if (target < 0 || (size_t)target >= out->block_count)
                return MIR_REWRITE_INVALID_MIR;
            MirAllocatedBlock *target_block = &out->blocks[target];
            int *next = realloc(target_block->predecessor_ids, (target_block->predecessor_count + 1) * sizeof(*next));
            if (!next)
                return MIR_REWRITE_OUT_OF_MEMORY;
            target_block->predecessor_ids = next;
            target_block->predecessor_ids[target_block->predecessor_count++] = (int)b;
        }
    }
    return MIR_REWRITE_OK;
}

static int instruction_is_defining_alloc(MirOp op){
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
    case MIR_INDIRECT_CALL:
    case MIR_STR_ADDR:
        return 1;
    default:
        return 0;
    }
}
MirRewriteStatus mir_promote_locals(MirModule *module){
    if (!module)
        return MIR_REWRITE_INVALID_MODULE;
    for (size_t f = 0; f < module->function_count; f++){
        MirFunction *function = &module->functions[f];
        int max_vreg = -1;
        for (size_t i = 0; i < function->parameter_count; i++){
            if (function->parameters[i].vreg > max_vreg)
                max_vreg = function->parameters[i].vreg;
        }
        for (size_t b = 0; b < function->block_count; b++){
            for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                const MirInstruction *instruction = &function->blocks[b].instructions[i];
                if (instruction_is_defining_alloc(instruction->op) && instruction->destination > max_vreg)
                    max_vreg = instruction->destination;
                size_t uses = 0;
                /* collect uses inline */
                switch (instruction->op){
                case MIR_MOV:
                case MIR_STORE:
                case MIR_NEG:
                case MIR_NOT:
                case MIR_FTOI:
                case MIR_ITOF:
                case MIR_BTOI:
                case MIR_ITOB:
                case MIR_BRANCH:
                case MIR_RETURN:
                    uses = 1;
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
                    uses = 2;
                    break;
                case MIR_CALL:
                    uses = instruction->argument_count;
                    break;
                case MIR_INDIRECT_CALL:
                    uses = instruction->argument_count + 1;
                    break;
                default:
                    break;
                }
                for (size_t u = 0; u < uses; u++){
                    int vreg = -1;
                    if (instruction->op == MIR_INDIRECT_CALL)
                        vreg = u == 0 ? instruction->source1 : instruction->arguments[u - 1];
                    else if (instruction->op == MIR_CALL)
                        vreg = instruction->arguments[u];
                    else if (u == 0)
                        vreg = instruction->source1;
                    else
                        vreg = instruction->source2;
                    if (vreg > max_vreg)
                        max_vreg = vreg;
                }
            }
        }
        int *promoted_ids = calloc(function->slot_count ? function->slot_count : 1, sizeof(*promoted_ids));
        if (!promoted_ids)
            return MIR_REWRITE_OUT_OF_MEMORY;
        for (size_t sl = 0; sl < function->slot_count; sl++)
            promoted_ids[sl] = -1;
        for (size_t sl = 0; sl < function->slot_count; sl++){
            int slot_id = function->slots[sl].slot_id;
            int captured = 0;
            for (size_t c = 0; c < function->capture_count; c++){
                if (function->captures[c].slot_id == slot_id)
                    captured = 1;
            }
            /* A slot captured by a nested function must stay in memory:
             * the nested function reaches it through the static link. */
            for (size_t cf = 0; cf < module->function_count && !captured; cf++){
                const MirFunction *other = &module->functions[cf];
                for (size_t c = 0; c < other->capture_count; c++){
                    if (other->captures[c].function_id == function->id &&
                        other->captures[c].variable_id == function->slots[sl].variable_id)
                        captured = 1;
                }
            }
            if (function->slots[sl].array_length)
                captured = 1;
            /* A slot whose address is taken must stay in memory:
             * stores through the pointer would bypass the register. */
            for (size_t b = 0; b < function->block_count && !captured; b++){
                for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                    const MirInstruction *candidate = &function->blocks[b].instructions[i];
                    if (candidate->op == MIR_ADDR && candidate->slot_id == slot_id)
                        captured = 1;
                }
            }
            if (captured || !function->block_count)
                continue;
            /* Eligible when every load is preceded by a store on
             * all paths from the entry block (must-defined
             * analysis over the CFG), or the slot is a parameter
             * (seeded from the parameter vreg at entry). One
             * promoted vreg redefined along paths replaces the
             * slot faithfully, like a machine register. */
            int has_param = 0;
            for (size_t p = 0; p < function->parameter_count; p++){
                if (function->parameters[p].variable_id == function->slots[sl].variable_id)
                    has_param = 1;
            }
            int *in_def = malloc(function->block_count * sizeof(*in_def));
            if (!in_def){
                free(promoted_ids);
                return MIR_REWRITE_OUT_OF_MEMORY;
            }
            for (size_t b = 0; b < function->block_count; b++)
                in_def[b] = b == 0 ? has_param : 1;
            int changed = 1;
            while (changed){
                changed = 0;
                for (size_t b = 1; b < function->block_count; b++){
                    if (!function->blocks[b].reachable)
                        continue;
                    int next = 1;
                    int seen_pred = 0;
                    for (size_t pi = 0; pi < function->blocks[b].predecessor_count; pi++){
                        int pred_id = function->blocks[b].predecessor_ids[pi];
                        size_t pred = 0;
                        int found_pred = 0;
                        for (size_t pb = 0; pb < function->block_count; pb++){
                            if (function->blocks[pb].id == pred_id){
                                pred = pb;
                                found_pred = 1;
                            }
                        }
                        if (!found_pred || !function->blocks[pred].reachable)
                            continue;
                        seen_pred = 1;
                        int pred_out = in_def[pred];
                        for (size_t i = 0; i < function->blocks[pred].instruction_count && !pred_out; i++){
                            const MirInstruction *instruction = &function->blocks[pred].instructions[i];
                            if (instruction->slot_id == slot_id && instruction->op == MIR_STORE)
                                pred_out = 1;
                        }
                        if (!pred_out)
                            next = 0;
                    }
                    if (seen_pred && next != in_def[b]){
                        in_def[b] = next;
                        changed = 1;
                    }
                }
            }
            int eligible = 1;
            for (size_t b = 0; b < function->block_count && eligible; b++){
                if (!function->blocks[b].reachable)
                    continue;
                int defined = in_def[b];
                for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                    const MirInstruction *instruction = &function->blocks[b].instructions[i];
                    if (instruction->slot_id != slot_id)
                        continue;
                    if (instruction->op == MIR_STORE)
                        defined = 1;
                    else if (instruction->op == MIR_LOAD && !defined)
                        eligible = 0;
                }
            }
            free(in_def);
            if (eligible)
                promoted_ids[sl] = ++max_vreg;
        }
        /* Seed promoted parameter slots from the parameter vregs
         * at the top of the entry block. */
        for (size_t p = 0; p < function->parameter_count; p++){
            int promoted = -1;
            MirValueKind seed_kind = function->parameters[p].kind;
            for (size_t sl = 0; sl < function->slot_count; sl++){
                if (function->slots[sl].variable_id == function->parameters[p].variable_id){
                    promoted = promoted_ids[sl];
                    seed_kind = function->slots[sl].kind;
                }
            }
            if (promoted < 0)
                continue;
            MirBasicBlock *entry = &function->blocks[0];
            MirInstruction *grown = realloc(entry->instructions,
                (entry->instruction_count + 1) * sizeof(*grown));
            if (!grown){
                free(promoted_ids);
                return MIR_REWRITE_OUT_OF_MEMORY;
            }
            entry->instructions = grown;
            memmove(&entry->instructions[1], &entry->instructions[0],
                    entry->instruction_count * sizeof(*entry->instructions));
            memset(&entry->instructions[0], 0, sizeof(entry->instructions[0]));
            entry->instructions[0].op = MIR_MOV;
            entry->instructions[0].destination = promoted;
            entry->instructions[0].source1 = function->parameters[p].vreg;
            entry->instructions[0].slot_id = -1;
            entry->instructions[0].kind = seed_kind;
            entry->instruction_count++;
        }
        {
            size_t position = 0;
            for (size_t b = 0; b < function->block_count; b++){
                function->blocks[b].start_index = position;
                position += function->blocks[b].instruction_count;
                function->blocks[b].end_index = position;
            }
        }
        for (size_t b = 0; b < function->block_count; b++){
            for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                MirInstruction *instruction = &function->blocks[b].instructions[i];
                if (instruction->op != MIR_LOAD && instruction->op != MIR_STORE)
                    continue;
                int promoted = -1;
                for (size_t sl = 0; sl < function->slot_count; sl++){
                    if (function->slots[sl].slot_id == instruction->slot_id)
                        promoted = promoted_ids[sl];
                }
                if (promoted < 0)
                    continue;
                if (instruction->op == MIR_LOAD){
                    instruction->op = MIR_MOV;
                    instruction->source1 = promoted;
                } else {
                    instruction->op = MIR_MOV;
                    instruction->destination = promoted;
                }
                instruction->slot_id = -1;
                free(instruction->name);
                instruction->name = NULL;
            }
        }
        free(promoted_ids);
    }
    return MIR_REWRITE_OK;
}
static double mir_profile_now_rw(void){
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
static int mir_profile_enabled_rw(void){
    static int enabled = -1;
    if (enabled < 0)
        enabled = getenv("NOLL_PROFILE") != NULL;
    return enabled;
}
static MirRewriteStatus mir_rewrite_impl(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, const MirLiveness *live, const MirInterference *graph, MirAllocatedModule **out_module){
    if (out_module)
        *out_module = NULL;
    if (!module || !out_module)
        return MIR_REWRITE_INVALID_MODULE;
    double profile_rw_t0 = mir_profile_now_rw();
    MirAllocStatus validated = mir_allocation_validate_precomputed(module, pool, allocation, live, graph);
    if (mir_profile_enabled_rw()) fprintf(stderr, "mir_rewrite analyses_validate ms=%.3f\n", (mir_profile_now_rw() - profile_rw_t0) * 1e3);
    double profile_rw_t1 = mir_profile_now_rw();
    if (validated == MIR_ALLOC_OUT_OF_MEMORY){
        return MIR_REWRITE_OUT_OF_MEMORY;
    }
    if (validated == MIR_ALLOC_INVALID_POOL){
        return MIR_REWRITE_INVALID_POOL;
    }
    if (validated == MIR_ALLOC_INVALID_MODULE){
        return MIR_REWRITE_INVALID_MODULE;
    }
    if (validated == MIR_ALLOC_INVALID_ALLOCATION){
        return MIR_REWRITE_INVALID_ALLOCATION;
    }
    if (validated != MIR_ALLOC_OK){
        return MIR_REWRITE_INVALID_MIR;
    }
    MirAllocatedModule *result = calloc(1, sizeof(*result));
    if (!result){
        return MIR_REWRITE_OUT_OF_MEMORY;
    }
    if (module->function_count){
        result->functions = calloc(module->function_count, sizeof(*result->functions));
        if (!result->functions){
            free(result);
                    return MIR_REWRITE_OUT_OF_MEMORY;
        }
        result->function_count = module->function_count;
    }
    if (module->string_count){
        result->strings = calloc(module->string_count, sizeof(*result->strings));
        result->string_lengths = malloc(module->string_count * sizeof(*result->string_lengths));
        if (!result->strings || !result->string_lengths){
            free(result->strings);
            free(result->string_lengths);
            result->strings = NULL;
            result->string_lengths = NULL;
            result->string_count = 0;
            mir_allocated_free(result);
                    return MIR_REWRITE_OUT_OF_MEMORY;
        }
        result->string_count = module->string_count;
        for (size_t i = 0; i < module->string_count; i++){
            result->strings[i] = malloc(module->string_lengths[i] ? module->string_lengths[i] : 1);
            if (!result->strings[i]){
                mir_allocated_free(result);
                        return MIR_REWRITE_OUT_OF_MEMORY;
            }
            memcpy(result->strings[i], module->strings[i], module->string_lengths[i]);
            result->string_lengths[i] = module->string_lengths[i];
        }
    }
    for (size_t i = 0; i < module->function_count; i++){
        MirRewriteStatus status = rewrite_function(&module->functions[i], &live->functions[i], &allocation->functions[i], pool, result->functions + i);
        if (status != MIR_REWRITE_OK){
            mir_allocated_free(result);
                    return status;
        }
    }
    if (mir_profile_enabled_rw()) fprintf(stderr, "mir_rewrite rewrite_loop ms=%.3f\n", (mir_profile_now_rw() - profile_rw_t1) * 1e3);
    *out_module = result;
    return MIR_REWRITE_OK;
}

MirRewriteStatus mir_rewrite_allocate_with_analyses(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, const MirLiveness *live, const MirInterference *graph, MirAllocatedModule **out_module){
    if (out_module)
        *out_module = NULL;
    if (!module || !out_module || !live || !graph)
        return MIR_REWRITE_INVALID_MODULE;
    if (live->function_count != module->function_count || graph->function_count != module->function_count)
        return MIR_REWRITE_INVALID_MODULE;
    return mir_rewrite_impl(module, pool, allocation, live, graph, out_module);
}
MirRewriteStatus mir_rewrite_allocate(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, MirAllocatedModule **out_module){
    if (out_module)
        *out_module = NULL;
    if (!module || !out_module)
        return MIR_REWRITE_INVALID_MODULE;
    MirLiveness *live = NULL;
    MirLivenessStatus live_status = mir_liveness_analyze(module, &live);
    if (live_status == MIR_LIVENESS_OUT_OF_MEMORY)
        return MIR_REWRITE_OUT_OF_MEMORY;
    if (live_status == MIR_LIVENESS_INVALID_MODULE){
        mir_liveness_free(live);
        return MIR_REWRITE_INVALID_MODULE;
    }
    if (live_status != MIR_LIVENESS_OK){
        mir_liveness_free(live);
        return MIR_REWRITE_INVALID_MIR;
    }
    MirInterference *graph = NULL;
    MirInterferenceStatus graph_status = mir_interference_build_with_live(module, live, &graph);
    if (graph_status == MIR_INTERFERE_OUT_OF_MEMORY){
        mir_interference_free(graph);
        mir_liveness_free(live);
        return MIR_REWRITE_OUT_OF_MEMORY;
    }
    if (graph_status != MIR_INTERFERE_OK){
        mir_interference_free(graph);
        mir_liveness_free(live);
        return MIR_REWRITE_INVALID_MIR;
    }
    MirRewriteStatus status = mir_rewrite_impl(module, pool, allocation, live, graph, out_module);
    mir_interference_free(graph);
    mir_liveness_free(live);
    return status;
}
void mir_allocated_free(MirAllocatedModule *module){
    if (!module)
        return;
    if (module->functions){
        for (size_t f = 0; f < module->function_count; f++){
            MirAllocatedFunction *function = &module->functions[f];
            free(function->name);
            if (function->parameters){
                for (size_t i = 0; i < function->parameter_count; i++)
                    free(function->parameters[i].name);
                free(function->parameters);
            }
            free(function->captures);
            if (function->slots){
                for (size_t i = 0; i < function->slot_count; i++)
                    free(function->slots[i].name);
                free(function->slots);
            }
            if (function->blocks){
                for (size_t b = 0; b < function->block_count; b++){
                    MirAllocatedBlock *block = &function->blocks[b];
                    for (size_t i = 0; i < block->instruction_count; i++)
                        allocated_instruction_dispose(&block->instructions[i]);
                    free(block->instructions);
                    free(block->successor_ids);
                    free(block->predecessor_ids);
                }
                free(function->blocks);
            }
        }
        free(module->functions);
    }
    for (size_t i = 0; i < module->string_count; i++)
        free(module->strings[i]);
    free(module->strings);
    free(module->string_lengths);
    free(module);
}
const char *mir_rewrite_status_string(MirRewriteStatus status){
    switch (status){
    case MIR_REWRITE_OK: return "ok";
    case MIR_REWRITE_INVALID_MODULE: return "invalid module";
    case MIR_REWRITE_INVALID_POOL: return "invalid pool";
    case MIR_REWRITE_INVALID_MIR: return "invalid MIR";
    case MIR_REWRITE_INVALID_ALLOCATION: return "invalid allocation";
    case MIR_REWRITE_NO_TEMP_REGISTER: return "no temporary register";
    case MIR_REWRITE_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
static int pool_index_of(const MirRegisterPool *pool, int physical){
    for (size_t i = 0; i < pool->register_count; i++){
        if (pool->registers[i].id == physical)
            return (int)i;
    }
    return -1;
}
static int register_operand_valid(const MirRegisterPool *pool, const MirAllocatedOperand *operand){
    if (operand->kind != MIR_OPERAND_REGISTER)
        return 0;
    int index = pool_index_of(pool, operand->physical_register);
    int operand_kind = operand->value_kind == MIR_VALUE_BOOL ? MIR_VALUE_INT : (int)operand->value_kind;
    return index >= 0 && (int)pool->registers[index].kind == operand_kind;
}
static int alloc_is_terminator(MirAllocOp op){
    return op == MIR_ALLOC_JUMP || op == MIR_ALLOC_BRANCH || op == MIR_ALLOC_RETURN;
}
static int alloc_is_definition(MirAllocOp op){
    switch (op){
    case MIR_ALLOC_CONST_INT:
    case MIR_ALLOC_CONST_FLOAT:
    case MIR_ALLOC_MOV:
    case MIR_ALLOC_LOAD:
    case MIR_ALLOC_NEG:
    case MIR_ALLOC_NOT:
    case MIR_ALLOC_ADD:
    case MIR_ALLOC_SUB:
    case MIR_ALLOC_MUL:
    case MIR_ALLOC_DIV:
    case MIR_ALLOC_MOD:
    case MIR_ALLOC_POW:
    case MIR_ALLOC_CMP:
    case MIR_ALLOC_AND:
    case MIR_ALLOC_OR:
    case MIR_ALLOC_FTOI:
    case MIR_ALLOC_ITOF:
    case MIR_ALLOC_BTOI:
    case MIR_ALLOC_ITOB:
    case MIR_ALLOC_TRUNC32:
    case MIR_ALLOC_TRUNC:
    case MIR_ALLOC_ADDR:
    case MIR_ALLOC_LOAD_MEM:
    case MIR_ALLOC_CALL:
        return 1;
    default:
        return 0;
    }
}
static MirAllocatedOperand *use_operand(MirAllocatedInstruction *instruction, const MirInstruction *original, size_t index){
    if (original->op == MIR_INDIRECT_CALL){
        if (index == 0)
            return &instruction->source1;
        if (index - 1 >= instruction->argument_count)
            return NULL;
        return &instruction->arguments[index - 1];
    }
    if (original->op == MIR_CALL){
        if (index >= instruction->argument_count)
            return NULL;
        return &instruction->arguments[index];
    }
    if (index == 0)
        return &instruction->source1;
    if (index == 1)
        return &instruction->source2;
    return NULL;
}
MirRewriteStatus mir_allocated_validate(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, const MirAllocatedModule *allocated){
    if (!module)
        return MIR_REWRITE_INVALID_MODULE;
    if (!allocated)
        return MIR_REWRITE_INVALID_ALLOCATION;
    MirAllocStatus alloc_status = mir_allocation_validate(module, pool, allocation);
    if (alloc_status == MIR_ALLOC_OUT_OF_MEMORY)
        return MIR_REWRITE_OUT_OF_MEMORY;
    if (alloc_status == MIR_ALLOC_INVALID_POOL)
        return MIR_REWRITE_INVALID_POOL;
    if (alloc_status == MIR_ALLOC_INVALID_MODULE)
        return MIR_REWRITE_INVALID_MODULE;
    if (alloc_status == MIR_ALLOC_INVALID_ALLOCATION)
        return MIR_REWRITE_INVALID_ALLOCATION;
    if (alloc_status != MIR_ALLOC_OK)
        return MIR_REWRITE_INVALID_MIR;
    if (allocated->function_count != module->function_count)
        return MIR_REWRITE_INVALID_ALLOCATION;
    if (module->function_count && !allocated->functions)
        return MIR_REWRITE_INVALID_ALLOCATION;
    for (size_t f = 0; f < module->function_count; f++){
        const MirFunction *function = &module->functions[f];
        const MirAllocatedFunction *alloc_function = &allocated->functions[f];
        const MirFunctionAllocation *fn_allocation = &allocation->functions[f];
        if (alloc_function->id != function->id || alloc_function->lexical_parent_id != function->lexical_parent_id ||
            alloc_function->return_kind != function->return_kind ||
            !alloc_function->name || !function->name || strcmp(alloc_function->name, function->name) != 0)
            return MIR_REWRITE_INVALID_ALLOCATION;
        if (alloc_function->parameter_count != function->parameter_count ||
            alloc_function->capture_count != function->capture_count ||
            alloc_function->slot_count != function->slot_count ||
            alloc_function->block_count != function->block_count)
            return MIR_REWRITE_INVALID_ALLOCATION;
        for (size_t p = 0; p < function->parameter_count; p++){
            const MirAllocatedParameter *param = &alloc_function->parameters[p];
            const MirVRegAssignment *assignment = find_assignment(fn_allocation, function->parameters[p].vreg);
            if (!assignment || param->vreg != function->parameters[p].vreg ||
                param->variable_id != function->parameters[p].variable_id ||
                param->kind != function->parameters[p].kind ||
                param->location.virtual_register != param->vreg ||
                (int)param->location.value_kind != (int)param->kind)
                return MIR_REWRITE_INVALID_ALLOCATION;
            if (assignment->location == MIR_LOCATION_REGISTER){
                if (param->location.kind != MIR_OPERAND_REGISTER || param->location.physical_register != assignment->physical_register)
                    return MIR_REWRITE_INVALID_ALLOCATION;
            } else if (param->location.kind != MIR_OPERAND_SPILL || param->location.spill_slot != assignment->spill_slot) {
                return MIR_REWRITE_INVALID_ALLOCATION;
            }
        }
        for (size_t c = 0; c < function->capture_count; c++){
            if (alloc_function->captures[c].slot_id != function->captures[c].slot_id ||
                alloc_function->captures[c].function_id != function->captures[c].function_id ||
                alloc_function->captures[c].variable_id != function->captures[c].variable_id)
                return MIR_REWRITE_INVALID_ALLOCATION;
        }
        for (size_t s = 0; s < function->slot_count; s++){
            if (alloc_function->slots[s].slot_id != function->slots[s].slot_id ||
                alloc_function->slots[s].variable_id != function->slots[s].variable_id ||
                alloc_function->slots[s].kind != function->slots[s].kind)
                return MIR_REWRITE_INVALID_ALLOCATION;
        }
        for (size_t b = 0; b < function->block_count; b++){
            const MirBasicBlock *block = &function->blocks[b];
            const MirAllocatedBlock *alloc_block = &alloc_function->blocks[b];
            if (alloc_block->id != block->id || !alloc_block->instruction_count || !alloc_block->instructions)
                return MIR_REWRITE_INVALID_ALLOCATION;
            const MirAllocatedInstruction *terminator = &alloc_block->instructions[alloc_block->instruction_count - 1];
            if (!alloc_is_terminator(terminator->op))
                return MIR_REWRITE_INVALID_ALLOCATION;
            for (size_t i = 0; i + 1 < alloc_block->instruction_count; i++){
                if (alloc_is_terminator(alloc_block->instructions[i].op))
                    return MIR_REWRITE_INVALID_ALLOCATION;
            }
            int expected[2];
            size_t expected_count = 0;
            if (terminator->op == MIR_ALLOC_JUMP){
                expected[expected_count++] = terminator->label_id;
            } else if (terminator->op == MIR_ALLOC_BRANCH){
                expected[expected_count++] = terminator->label_id;
                if ((int)b + 1 != terminator->label_id)
                    expected[expected_count++] = (int)b + 1;
            }
            if (alloc_block->successor_count != expected_count)
                return MIR_REWRITE_INVALID_ALLOCATION;
            for (size_t e = 0; e < expected_count; e++){
                int found = 0;
                for (size_t s = 0; s < alloc_block->successor_count; s++){
                    if (alloc_block->successor_ids[s] == expected[e])
                        found = 1;
                }
                if (!found)
                    return MIR_REWRITE_INVALID_ALLOCATION;
            }
            size_t expected_preds = 0;
            for (size_t p = 0; p < alloc_function->block_count; p++){
                const MirAllocatedBlock *pred = &alloc_function->blocks[p];
                for (size_t s = 0; s < pred->successor_count; s++){
                    if (pred->successor_ids[s] == (int)b)
                        expected_preds++;
                }
            }
            if (alloc_block->predecessor_count != expected_preds)
                return MIR_REWRITE_INVALID_ALLOCATION;
            int *active = NULL;
            if (pool->register_count){
                active = malloc(pool->register_count * sizeof(*active));
                if (!active)
                    return MIR_REWRITE_OUT_OF_MEMORY;
                for (size_t p = 0; p < pool->register_count; p++)
                    active[p] = -1;
            }
            size_t original_index = 0;
            MirRewriteStatus status = MIR_REWRITE_OK;
            for (size_t ai = 0; ai < alloc_block->instruction_count && status == MIR_REWRITE_OK; ai++){
                MirAllocatedInstruction *instruction = &alloc_block->instructions[ai];
                if (instruction->op == MIR_ALLOC_RELOAD){
                    const MirVRegAssignment *assignment = instruction->destination.virtual_register >= 0 ? find_assignment(fn_allocation, instruction->destination.virtual_register) : NULL;
                    if (!register_operand_valid(pool, &instruction->destination) ||
                        instruction->source1.kind != MIR_OPERAND_SPILL ||
                        instruction->source1.virtual_register != instruction->destination.virtual_register ||
                        !assignment || assignment->location != MIR_LOCATION_SPILL ||
                        instruction->source1.spill_slot != assignment->spill_slot ||
                        (int)instruction->destination.value_kind != (int)assignment->kind ||
                        (int)instruction->source1.value_kind != (int)assignment->kind){
                        status = MIR_REWRITE_INVALID_ALLOCATION;
                        break;
                    }
                    if (active)
                        active[pool_index_of(pool, instruction->destination.physical_register)] = instruction->destination.virtual_register;
                    continue;
                }
                if (instruction->op == MIR_ALLOC_SPILL_STORE){
                    if (!ai || !register_operand_valid(pool, &instruction->source1) ||
                        instruction->destination.kind != MIR_OPERAND_SPILL){
                        status = MIR_REWRITE_INVALID_ALLOCATION;
                        break;
                    }
                    MirAllocatedInstruction *previous = &alloc_block->instructions[ai - 1];
                    const MirVRegAssignment *assignment = find_assignment(fn_allocation, instruction->destination.virtual_register);
                    if (!alloc_is_definition(previous->op) ||
                        previous->destination.kind != MIR_OPERAND_REGISTER ||
                        previous->destination.physical_register != instruction->source1.physical_register ||
                        previous->destination.virtual_register != instruction->destination.virtual_register ||
                        instruction->source1.virtual_register != instruction->destination.virtual_register ||
                        !assignment || assignment->location != MIR_LOCATION_SPILL ||
                        instruction->destination.spill_slot != assignment->spill_slot){
                        status = MIR_REWRITE_INVALID_ALLOCATION;
                        break;
                    }
                    if (active)
                        active[pool_index_of(pool, instruction->source1.physical_register)] = -1;
                    continue;
                }
                if (original_index >= block->instruction_count){
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                    break;
                }
                const MirInstruction *original = &block->instructions[original_index];
                if (instruction->op != (MirAllocOp)alloc_op_for(original->op) ||
                    instruction->line != original->line || instruction->column != original->column ||
                    instruction->kind != original->kind || instruction->binary_op != original->binary_op ||
                    instruction->int_value != original->int_value || instruction->float_value != original->float_value){
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                    break;
                }
                if ((original->op == MIR_LOAD || original->op == MIR_STORE) && instruction->slot_id != original->slot_id)
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                if ((original->op == MIR_JUMP || original->op == MIR_BRANCH) && instruction->label_id != original->label_id)
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                if ((original->op == MIR_CALL || original->op == MIR_INDIRECT_CALL) &&
                    (instruction->function_id != original->function_id || instruction->argument_count != original->argument_count ||
                     !instruction->name || !original->name || strcmp(instruction->name, original->name) != 0))
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                if (status != MIR_REWRITE_OK)
                    break;
                if (original->op != MIR_CALL && original->op != MIR_INDIRECT_CALL && instruction->argument_count)
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                int definition = is_definition_op(original->op);
                const MirVRegAssignment *dest_assignment = NULL;
                if (definition){
                    dest_assignment = find_assignment(fn_allocation, original->destination);
                    if (!dest_assignment || instruction->destination.virtual_register != original->destination ||
                        (int)instruction->destination.value_kind != (int)dest_assignment->kind ||
                        !register_operand_valid(pool, &instruction->destination))
                        status = MIR_REWRITE_INVALID_ALLOCATION;
                    else if (dest_assignment->location == MIR_LOCATION_REGISTER &&
                             instruction->destination.physical_register != dest_assignment->physical_register)
                        status = MIR_REWRITE_INVALID_ALLOCATION;
                    else if (dest_assignment->location == MIR_LOCATION_SPILL &&
                             (ai + 1 >= alloc_block->instruction_count || alloc_block->instructions[ai + 1].op != MIR_ALLOC_SPILL_STORE))
                        status = MIR_REWRITE_INVALID_ALLOCATION;
                } else if (instruction->destination.virtual_register != -1) {
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                }
                if (status != MIR_REWRITE_OK)
                    break;
                size_t uses = instruction_use_count(original);
                for (size_t u = 0; u < uses && status == MIR_REWRITE_OK; u++){
                    MirAllocatedOperand *operand = use_operand(instruction, original, u);
                    int vreg = instruction_use_at(original, u);
                    const MirVRegAssignment *assignment = find_assignment(fn_allocation, vreg);
                    if (!operand || !assignment || operand->virtual_register != vreg ||
                        (int)operand->value_kind != (int)assignment->kind ||
                        !register_operand_valid(pool, operand)){
                        status = MIR_REWRITE_INVALID_ALLOCATION;
                        break;
                    }
                    if (assignment->location == MIR_LOCATION_REGISTER){
                        if (operand->physical_register != assignment->physical_register)
                            status = MIR_REWRITE_INVALID_ALLOCATION;
                    } else {
                        int pool_index = pool_index_of(pool, operand->physical_register);
                        if (!active || pool_index < 0 || active[pool_index] != vreg)
                            status = MIR_REWRITE_INVALID_ALLOCATION;
                    }
                }
                if (status != MIR_REWRITE_OK)
                    break;
                if (uses < 2 && original->op != MIR_CALL && original->op != MIR_INDIRECT_CALL && instruction->source2.virtual_register != -1)
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                if (uses == 0 && instruction->source1.virtual_register != -1)
                    status = MIR_REWRITE_INVALID_ALLOCATION;
                if (status != MIR_REWRITE_OK)
                    break;
                if (definition && active){
                    int pool_index = pool_index_of(pool, instruction->destination.physical_register);
                    if (pool_index >= 0)
                        active[pool_index] = -1;
                }
                original_index++;
            }
            free(active);
            if (status != MIR_REWRITE_OK)
                return status;
            if (original_index != block->instruction_count)
                return MIR_REWRITE_INVALID_ALLOCATION;
        }
    }
    return MIR_REWRITE_OK;
}
