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
/* Single-definition constant lookup for rematerializing reloads:
 * a spilled const vreg reloads as an immediate materialization
 * into the same temp a slot reload would use, so temporary
 * demand is identical to ordinary spill reloads. The spill slot
 * store at the definition is kept, so this is a pure lowering
 * choice at reload sites. */
static int find_const_def(const MirFunction *function, int vreg, int *is_float, int64_t *ival, double *fval){
    int found = 0;
    for (size_t b = 0; b < function->block_count; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirInstruction *instruction = &block->instructions[i];
            if (instruction->destination != vreg)
                continue;
            if (found)
                return 0;
            if (instruction->op == MIR_CONST_INT){
                *is_float = 0;
                *ival = instruction->int_value;
                found = 1;
            } else if (instruction->op == MIR_CONST_FLOAT){
                *is_float = 1;
                *fval = instruction->float_value;
                found = 1;
            } else {
                return 0;
            }
        }
    }
    return found;
}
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
                    {
                        int remat_float = 0;
                        int64_t remat_ival = 0;
                        double remat_fval = 0.0;
                        /* Rematerialization marker: op stays RELOAD
                         * (validator alignment unchanged); return_memory
                         * 1/2 flags int/float const in int_value/
                         * float_value. The spill slot store at the
                         * definition is retained, so this is a pure
                         * lowering choice at reload sites with
                         * identical temp demand. */
                        if (find_const_def(function, temps[t].vreg, &remat_float, &remat_ival, &remat_fval)){
                            reload.return_memory = remat_float ? 2 : 1;
                            reload.int_value = remat_ival;
                            reload.float_value = remat_fval;
                            reload.source1 = operand_spill(temps[t].spill_slot, temps[t].vreg, temps[t].kind);
                        } else {
                            reload.source1 = operand_spill(temps[t].spill_slot, temps[t].vreg, temps[t].kind);
                        }
                    }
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
/* ---- Field promotion for invariant pointers (Round 16) ----
 * For a natural loop in which every memory access goes through
 * one loop-invariant pointer vreg at constant offsets, no calls
 * occur, and every exit block is reachable only from the loop,
 * fields are loaded once in the preheader, kept in fresh vregs
 * across the loop, and stored back on every exit. The pointed-to
 * memory may be mutated by the loop's own stores (which become
 * register writes); nothing else can observe it mid-loop because
 * calls and unmatched memory ops abort the transformation.
 * The pointer variable itself is never redefined in the loop. */
typedef struct {
    int64_t offset;
    int field_vreg;
    MirValueKind kind;
    int width;
} FieldSlot;
typedef struct {
    size_t block;
    size_t index;
    int is_store;
    int64_t offset;
    int value_vreg;
} FieldAccess;
static int fp_block_index(const MirFunction *function, int block_id){
    for (size_t i = 0; i < function->block_count; i++)
        if (function->blocks[i].id == block_id)
            return (int)i;
    return -1;
}
static MirInstruction fp_make_instr(MirOp op, int dest, int s1, int s2, MirValueKind kind){
    MirInstruction instruction;
    memset(&instruction, 0, sizeof(instruction));
    instruction.op = op;
    instruction.destination = dest;
    instruction.source1 = s1;
    instruction.source2 = s2;
    instruction.slot_id = -1;
    instruction.label_id = -1;
    instruction.function_id = -1;
    instruction.kind = kind;
    instruction.line = 1;
    instruction.column = 1;
    return instruction;
}
static int fp_insert_before(MirBasicBlock *block, size_t index, const MirInstruction *instruction){
    MirInstruction *grown = realloc(block->instructions, (block->instruction_count + 1) * sizeof(*grown));
    if (!grown)
        return 0;
    block->instructions = grown;
    memmove(&block->instructions[index + 1], &block->instructions[index],
            (block->instruction_count - index) * sizeof(*block->instructions));
    block->instructions[index] = *instruction;
    block->instruction_count++;
    return 1;
}
static int fp_append_block(MirFunction *function, int *next_block_id){
    MirBasicBlock *grown = realloc(function->blocks, (function->block_count + 1) * sizeof(*grown));
    if (!grown)
        return -1;
    function->blocks = grown;
    size_t idx = function->block_count++;
    memset(&function->blocks[idx], 0, sizeof(function->blocks[idx]));
    function->blocks[idx].id = (*next_block_id)++;
    function->blocks[idx].reachable = 1;
    function->blocks[idx].immediate_dominator = -1;
    return (int)idx;
}
static int fp_set_successors(MirBasicBlock *block, const int *ids, size_t count){
    free(block->successor_ids);
    block->successor_ids = NULL;
    block->successor_count = 0;
    if (!count)
        return 1;
    block->successor_ids = malloc(count * sizeof(*block->successor_ids));
    if (!block->successor_ids)
        return 0;
    memcpy(block->successor_ids, ids, count * sizeof(*ids));
    block->successor_count = count;
    return 1;
}
static int fp_add_predecessor(MirBasicBlock *block, int pred_id){
    int *grown = realloc(block->predecessor_ids, (block->predecessor_count + 1) * sizeof(*grown));
    if (!grown)
        return 0;
    block->predecessor_ids = grown;
    block->predecessor_ids[block->predecessor_count++] = pred_id;
    return 1;
}
/* Split block at at_index: the tail moves to a new successor block
 * A; the original block now ends with BRANCH(clone -> S), JUMP A,
 * where S contains field store trios then JUMP A. Used to guard
 * field writebacks so zero-trip loops never dereference. */
static int fp_split_block(MirFunction *function, size_t block_idx, size_t at_index, int clone_vreg,
                          const FieldSlot *fields, size_t field_count, int pointer_vreg,
                          int *next_vreg, int *next_block_id){
    int orig_id = function->blocks[block_idx].id;
    int orig_succ_count = (int)function->blocks[block_idx].successor_count;
    int *orig_succs = NULL;
    if (orig_succ_count > 0){
        orig_succs = malloc((size_t)orig_succ_count * sizeof(*orig_succs));
        if (!orig_succs)
            return -1;
        memcpy(orig_succs, function->blocks[block_idx].successor_ids, (size_t)orig_succ_count * sizeof(*orig_succs));
    }
    int orig_has_return = function->blocks[block_idx].has_return;
    size_t orig_count = function->blocks[block_idx].instruction_count;
    if (at_index > orig_count){
        free(orig_succs);
        return -1;
    }
    int a_idx = fp_append_block(function, next_block_id);
    if (a_idx < 0){
        free(orig_succs);
        return -1;
    }
    int s_idx = fp_append_block(function, next_block_id);
    if (s_idx < 0){
        free(orig_succs);
        return -1;
    }
    int a_id = function->blocks[a_idx].id;
    int s_id = function->blocks[s_idx].id;
    /* A gets the tail. */
    {
        MirBasicBlock *a_block = &function->blocks[a_idx];
        size_t tail_count = orig_count - at_index;
        a_block->instructions = malloc((tail_count ? tail_count : 1) * sizeof(*a_block->instructions));
        if (!a_block->instructions){
            free(orig_succs);
            return -1;
        }
        if (tail_count)
            memcpy(a_block->instructions, &function->blocks[block_idx].instructions[at_index],
                   tail_count * sizeof(*a_block->instructions));
        a_block->instruction_count = tail_count;
        a_block->has_return = orig_has_return;
        a_block->immediate_dominator = orig_id;
        int a_succ[1];
        (void)a_succ;
        if (!fp_set_successors(a_block, orig_succs, (size_t)orig_succ_count)){
            free(orig_succs);
            return -1;
        }
        int a_preds[2];
        a_preds[0] = orig_id;
        a_preds[1] = s_id;
        a_block->predecessor_ids = malloc(2 * sizeof(*a_block->predecessor_ids));
        if (!a_block->predecessor_ids){
            free(orig_succs);
            return -1;
        }
        memcpy(a_block->predecessor_ids, a_preds, sizeof(a_preds));
        a_block->predecessor_count = 2;
    }
    /* S gets the store trios + jump to A. */
    {
        MirBasicBlock *s_block = &function->blocks[s_idx];
        for (size_t fq = 0; fq < field_count; fq++){
            int const_vreg = ++(*next_vreg);
            int addr_vreg = ++(*next_vreg);
            MirInstruction cinstr = fp_make_instr(MIR_CONST_INT, const_vreg, -1, -1, MIR_VALUE_INT);
            cinstr.int_value = fields[fq].offset;
            MirInstruction addinstr = fp_make_instr(MIR_ADD, addr_vreg, pointer_vreg, const_vreg, MIR_VALUE_INT);
            MirInstruction storeinstr = fp_make_instr(MIR_STORE_MEM, -1, fields[fq].field_vreg, addr_vreg, fields[fq].kind);
            if (!fp_insert_before(s_block, s_block->instruction_count, &cinstr) ||
                !fp_insert_before(s_block, s_block->instruction_count, &addinstr) ||
                !fp_insert_before(s_block, s_block->instruction_count, &storeinstr)){
                free(orig_succs);
                return -1;
            }
        }
        MirInstruction jumpinstr = fp_make_instr(MIR_JUMP, -1, -1, -1, MIR_VALUE_INT);
        jumpinstr.label_id = a_id;
        if (!fp_insert_before(s_block, s_block->instruction_count, &jumpinstr)){
            free(orig_succs);
            return -1;
        }
        int s_succ[1] = {a_id};
        if (!fp_set_successors(s_block, s_succ, 1)){
            free(orig_succs);
            return -1;
        }
        s_block->predecessor_ids = malloc(sizeof(*s_block->predecessor_ids));
        if (!s_block->predecessor_ids){
            free(orig_succs);
            return -1;
        }
        s_block->predecessor_ids[0] = orig_id;
        s_block->predecessor_count = 1;
        s_block->immediate_dominator = orig_id;
    }
    /* Original block: truncate at at_index, branch to S, jump A. */
    {
        MirBasicBlock *orig_block = &function->blocks[block_idx];
        orig_block->instruction_count = at_index;
        MirInstruction branchinstr = fp_make_instr(MIR_BRANCH, -1, clone_vreg, -1, MIR_VALUE_INT);
        branchinstr.label_id = s_id;
        MirInstruction jumpinstr = fp_make_instr(MIR_JUMP, -1, -1, -1, MIR_VALUE_INT);
        jumpinstr.label_id = a_id;
        if (!fp_insert_before(orig_block, orig_block->instruction_count, &branchinstr) ||
            !fp_insert_before(orig_block, orig_block->instruction_count, &jumpinstr)){
            free(orig_succs);
            return -1;
        }
        orig_block->has_return = 0;
        int orig_succ2[2];
        orig_succ2[0] = s_id;
        orig_succ2[1] = a_id;
        /* Successors were moved to A; A inherits them (set above).
         * Now point A back at the original block as predecessor
         * is already recorded; original's succ list becomes S,A. */
        if (!fp_set_successors(orig_block, orig_succ2, 2)){
            free(orig_succs);
            return -1;
        }
    }
    /* Fix predecessor lists of original successors: B -> A. */
    for (int si = 0; si < orig_succ_count; si++){
        int succ_idx = fp_block_index(function, orig_succs[si]);
        if (succ_idx < 0)
            continue;
        MirBasicBlock *succ_block = &function->blocks[succ_idx];
        for (size_t pi = 0; pi < succ_block->predecessor_count; pi++)
            if (succ_block->predecessor_ids[pi] == orig_id)
                succ_block->predecessor_ids[pi] = a_id;
    }
    free(orig_succs);
    return 0;
}
void mir_promote_fields(MirModule *module){
    if (!module)
        return;
    for (size_t fn = 0; fn < module->function_count; fn++){
        MirFunction *function = &module->functions[fn];
        size_t nb = function->block_count;
        if (nb < 3)
            continue;
        size_t words = (nb + 63) / 64;
        unsigned long long *dom = calloc(nb * words, sizeof(*dom));
        unsigned long long *next_dom = malloc(nb * words * sizeof(*dom));
        unsigned char *reachable = calloc(nb, sizeof(*reachable));
        size_t *stack = malloc(nb * sizeof(*stack));
        int *def_counts = NULL;
        int fp_max_vreg = -1;
        int64_t *const_vals = NULL;
        unsigned char *const_ok = NULL;
        int *def_block = NULL;
        if (!dom || !next_dom || !reachable || !stack)
            goto fp_done;
        {
            size_t depth = 0;
            reachable[0] = 1;
            stack[depth++] = 0;
            while (depth){
                size_t cur = stack[--depth];
                const MirBasicBlock *block = &function->blocks[cur];
                for (size_t s = 0; s < block->successor_count; s++){
                    int succ = fp_block_index(function, block->successor_ids[s]);
                    if (succ >= 0 && !reachable[succ]){
                        reachable[succ] = 1;
                        stack[depth++] = (size_t)succ;
                    }
                }
            }
            for (size_t b = 0; b < nb; b++){
                unsigned long long *set = &dom[b * words];
                if (b == 0){
                    set[0] = 1ULL;
                } else {
                    for (size_t w = 0; w < words; w++)
                        set[w] = ~0ULL;
                    if (nb % 64)
                        set[words - 1] = (1ULL << (nb % 64)) - 1ULL;
                }
            }
            int changed = 1;
            for (int round = 0; round < 1000 && changed; round++){
                changed = 0;
                for (size_t b = 1; b < nb; b++){
                    if (!reachable[b])
                        continue;
                    const MirBasicBlock *block = &function->blocks[b];
                    int first = 1;
                    unsigned long long *target = &next_dom[b * words];
                    memset(target, 0, words * sizeof(*target));
                    for (size_t pi = 0; pi < block->predecessor_count; pi++){
                        int pred = fp_block_index(function, block->predecessor_ids[pi]);
                        if (pred < 0 || !reachable[pred])
                            continue;
                        if (first){
                            memcpy(target, &dom[(size_t)pred * words], words * sizeof(*target));
                            first = 0;
                        } else {
                            for (size_t w = 0; w < words; w++)
                                target[w] &= dom[(size_t)pred * words + w];
                        }
                    }
                    if (first)
                        continue;
                    target[b / 64] |= 1ULL << (b % 64);
                    if (memcmp(target, &dom[b * words], words * sizeof(*target)) != 0){
                        memcpy(&dom[b * words], target, words * sizeof(*target));
                        changed = 1;
                    }
                }
            }
        }
        {
            int max_vreg = -1;
            for (size_t b = 0; b < nb; b++)
                for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                    const MirInstruction *instruction = &function->blocks[b].instructions[i];
                    int vs[3] = {instruction->destination, instruction->source1, instruction->source2};
                    for (int o = 0; o < 3; o++)
                        if (vs[o] > max_vreg)
                            max_vreg = vs[o];
                    for (size_t a = 0; a < instruction->argument_count; a++)
                        if (instruction->arguments[a] > max_vreg)
                            max_vreg = instruction->arguments[a];
                }
            for (size_t pi = 0; pi < function->parameter_count; pi++)
                if (function->parameters[pi].vreg > max_vreg)
                    max_vreg = function->parameters[pi].vreg;
            if (max_vreg < 0)
                goto fp_done;
            fp_max_vreg = max_vreg;
            def_counts = calloc((size_t)max_vreg + 1, sizeof(*def_counts));
            const_vals = calloc((size_t)max_vreg + 1, sizeof(*const_vals));
            const_ok = calloc((size_t)max_vreg + 1, sizeof(*const_ok));
            def_block = malloc(((size_t)max_vreg + 1) * sizeof(*def_block));
            if (!def_counts || !const_vals || !const_ok || !def_block)
                goto fp_done;
            for (size_t i = 0; i <= (size_t)max_vreg; i++)
                def_block[i] = -1;
            for (size_t b = 0; b < nb; b++)
                for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                    const MirInstruction *instruction = &function->blocks[b].instructions[i];
                    int dest = instruction->destination;
                    if (dest < 0)
                        continue;
                    def_counts[dest]++;
                    def_block[dest] = (int)b;
                    if (instruction->op == MIR_CONST_INT){
                        const_vals[dest] = instruction->int_value;
                        const_ok[dest] = 1;
                    }
                }
            for (size_t i = 0; i <= (size_t)max_vreg; i++)
                if (def_counts[i] != 1)
                    const_ok[i] = 0;
        }
        for (size_t b = 0; b < nb; b++){
            const MirBasicBlock *back_block = &function->blocks[b];
            if (!reachable[b])
                continue;
            for (size_t s = 0; s < back_block->successor_count; s++){
                int header = fp_block_index(function, back_block->successor_ids[s]);
                if (header < 0 || !reachable[header] || (size_t)header == b)
                    continue;
                if (!(dom[b * words + (size_t)header / 64] & (1ULL << ((size_t)header % 64))))
                    continue;
                unsigned char *in_loop = calloc(nb, sizeof(*in_loop));
                size_t *work = malloc(nb * sizeof(*work));
                if (!in_loop || !work){
                    free(in_loop);
                    free(work);
                    continue;
                }
                size_t work_count = 0;
                in_loop[header] = 1;
                in_loop[b] = 1;
                work[work_count++] = b;
                while (work_count){
                    size_t cur = work[--work_count];
                    const MirBasicBlock *cur_block = &function->blocks[cur];
                    for (size_t pi = 0; pi < cur_block->predecessor_count; pi++){
                        int pred = fp_block_index(function, cur_block->predecessor_ids[pi]);
                        if (pred >= 0 && !in_loop[pred]){
                            in_loop[pred] = 1;
                            work[work_count++] = (size_t)pred;
                        }
                    }
                }
                free(work);
                int preheader = -1;
                int outside_count = 0;
                const MirBasicBlock *header_block = &function->blocks[header];
                for (size_t pi = 0; pi < header_block->predecessor_count; pi++){
                    int pred = fp_block_index(function, header_block->predecessor_ids[pi]);
                    if (pred >= 0 && !in_loop[pred]){
                        preheader = pred;
                        outside_count++;
                    }
                }
                if (outside_count != 1){
                    free(in_loop);
                    continue;
                }
                const MirBasicBlock *pre_block = &function->blocks[preheader];
                if (pre_block->successor_count != 1 ||
                    fp_block_index(function, pre_block->successor_ids[0]) != header){
                    free(in_loop);
                    continue;
                }
                int dominates_all = 1;
                for (size_t lb = 0; lb < nb; lb++){
                    if (in_loop[lb] &&
                        !(dom[lb * words + (size_t)preheader / 64] & (1ULL << ((size_t)preheader % 64))))
                        dominates_all = 0;
                }
                if (!dominates_all){
                    free(in_loop);
                    continue;
                }
                /* Pass 1: collect accesses, determine pointer. */
                FieldAccess *accesses = NULL;
                size_t access_count = 0;
                size_t access_capacity = 0;
                FieldSlot *fields = NULL;
                size_t field_count = 0;
                size_t field_capacity = 0;
                int pointer_vreg = -1;
                int abort_loop = 0;
                int oom = 0;
                for (size_t lb = 0; lb < nb && !abort_loop && !oom; lb++){
                    if (!in_loop[lb])
                        continue;
                    const MirBasicBlock *block = &function->blocks[lb];
                    for (size_t i = 0; i < block->instruction_count && !abort_loop; i++){
                        const MirInstruction *instruction = &block->instructions[i];
                        if (instruction->op == MIR_CALL || instruction->op == MIR_INDIRECT_CALL){
                            abort_loop = 1;
                            break;
                        }
                        if (instruction->op != MIR_LOAD_MEM && instruction->op != MIR_STORE_MEM)
                            continue;
                        int is_store = instruction->op == MIR_STORE_MEM;
                        int addr_vreg = is_store ? instruction->source2 : instruction->source1;
                        /* Find the ADD defining addr_vreg in this block. */
                        const MirInstruction *add = NULL;
                        size_t add_index = 0;
                        int found_add = 0;
                        for (size_t j = 0; j < block->instruction_count; j++){
                            const MirInstruction *cand = &block->instructions[j];
                            if (cand->op == MIR_ADD && cand->destination == addr_vreg){
                                add = cand;
                                add_index = j;
                                found_add = 1;
                            }
                        }
                        if (addr_vreg < 0 || addr_vreg > fp_max_vreg ||
                            def_counts[addr_vreg] != 1){
                            abort_loop = 1;
                            break;
                        }
                        if (!found_add){
                            /* Offset-0 access: address is the pointer
                             * copy itself (MOV from the promoted
                             * pointer) or the promoted pointer vreg
                             * directly. */
                            int base_copy = -1;
                            for (size_t j = 0; j < block->instruction_count; j++){
                                const MirInstruction *cand = &block->instructions[j];
                                if (cand->op == MIR_MOV && cand->destination == addr_vreg)
                                    base_copy = cand->source1;
                            }
                            if (base_copy < 0 && def_block[addr_vreg] >= 0 && !in_loop[def_block[addr_vreg]])
                                base_copy = addr_vreg;
                            if (base_copy < 0){
                                abort_loop = 1;
                                break;
                            }
                            int resolved0 = base_copy;
                            if (resolved0 < 0 || resolved0 > fp_max_vreg || def_block[resolved0] < 0 ||
                                in_loop[def_block[resolved0]]){
                                /* Parameter vregs have no defining
                                 * instruction; the promoted seed MOV
                                 * in the entry block defines the
                                 * promoted vreg, handled above via
                                 * base_copy == addr_vreg case. */
                                int is_param0 = 0;
                                for (size_t pi = 0; pi < function->parameter_count; pi++)
                                    if (function->parameters[pi].vreg == resolved0)
                                        is_param0 = 1;
                                if (!is_param0){
                                    abort_loop = 1;
                                    break;
                                }
                            }
                            if (pointer_vreg < 0)
                                pointer_vreg = resolved0;
                            else if (pointer_vreg != resolved0){
                                abort_loop = 1;
                                break;
                            }
                            if (access_count == access_capacity){
                                size_t next = access_capacity ? access_capacity * 2 : 16;
                                FieldAccess *grown_a = realloc(accesses, next * sizeof(*grown_a));
                                if (!grown_a){ oom = 1; break; }
                                accesses = grown_a;
                                access_capacity = next;
                            }
                            accesses[access_count].block = lb;
                            accesses[access_count].index = i;
                            accesses[access_count].is_store = is_store;
                            accesses[access_count].offset = 0;
                            accesses[access_count].value_vreg = is_store ? instruction->source1 : instruction->destination;
                            access_count++;
                            int field_found0 = 0;
                            int access_width0 = (instruction->int_value == 1 || instruction->int_value == 2) ? 1 : 8;
                            for (size_t fq = 0; fq < field_count; fq++){
                                if (fields[fq].offset == 0){
                                    field_found0 = 1;
                                    if (fields[fq].kind != instruction->kind || fields[fq].width != access_width0)
                                        abort_loop = 1;
                                }
                            }
                            if (abort_loop)
                                break;
                            if (!field_found0){
                                if (field_count == field_capacity){
                                    size_t next = field_capacity ? field_capacity * 2 : 8;
                                    FieldSlot *grown_f = realloc(fields, next * sizeof(*grown_f));
                                    if (!grown_f){ oom = 1; break; }
                                    fields = grown_f;
                                    field_capacity = next;
                                }
                                fields[field_count].offset = 0;
                                fields[field_count].field_vreg = -1;
                                fields[field_count].kind = instruction->kind;
                                field_count++;
                            }
                            continue;
                        }
                        /* Address must be used only by this access. */
                        size_t addr_uses = 0;
                        for (size_t ub = 0; ub < nb; ub++){
                            const MirBasicBlock *ublock = &function->blocks[ub];
                            for (size_t ui = 0; ui < ublock->instruction_count; ui++){
                                const MirInstruction *use = &ublock->instructions[ui];
                                if (use->source1 == addr_vreg || use->source2 == addr_vreg)
                                    addr_uses++;
                                for (size_t a = 0; a < use->argument_count; a++)
                                    if (use->arguments[a] == addr_vreg)
                                        addr_uses++;
                            }
                        }
                        if (addr_uses != 1){
                            abort_loop = 1;
                            break;
                        }
                        /* Orient: one side const offset, other base. */
                        int64_t offset = 0;
                        int base_vreg = -1;
                        int const_side = -1;
                        for (int o = 0; o < 2; o++){
                            int cand_vreg = o == 0 ? add->source1 : add->source2;
                            int other_vreg = o == 0 ? add->source2 : add->source1;
                            if (cand_vreg >= 0 && cand_vreg <= fp_max_vreg && const_ok[cand_vreg]){
                                offset = const_vals[cand_vreg];
                                base_vreg = other_vreg;
                                const_side = o;
                                break;
                            }
                        }
                        if (const_side < 0 || base_vreg < 0){
                            abort_loop = 1;
                            break;
                        }
                        /* Resolve base through one MOV copy. */
                        int resolved = base_vreg;
                        {
                            int bdef_block = (base_vreg <= fp_max_vreg) ? def_block[base_vreg] : -1;
                            if (bdef_block >= 0 && in_loop[bdef_block]){
                                const MirBasicBlock *bblock = &function->blocks[bdef_block];
                                for (size_t bi = 0; bi < bblock->instruction_count; bi++){
                                    const MirInstruction *binstr = &bblock->instructions[bi];
                                    if (binstr->destination == base_vreg && binstr->op == MIR_MOV)
                                        resolved = binstr->source1;
                                }
                            }
                        }
                        {
                            int resolved_is_param = 0;
                            for (size_t pi = 0; pi < function->parameter_count; pi++)
                                if (function->parameters[pi].vreg == resolved)
                                    resolved_is_param = 1;
                            if (!resolved_is_param && (resolved < 0 || resolved > fp_max_vreg || def_block[resolved] < 0 ||
                                in_loop[def_block[resolved]])){
                                abort_loop = 1;
                                break;
                            }
                        }
                        if (pointer_vreg < 0)
                            pointer_vreg = resolved;
                        else if (pointer_vreg != resolved){
                            abort_loop = 1;
                            break;
                        }
                        MirValueKind access_kind = is_store ? instruction->source1 >= 0 ? function->blocks[lb].instructions[i].kind : MIR_VALUE_INT : instruction->kind;
                        (void)access_kind;
                        /* Record access + field. */
                        if (access_count == access_capacity){
                            size_t next = access_capacity ? access_capacity * 2 : 16;
                            FieldAccess *grown_a = realloc(accesses, next * sizeof(*grown_a));
                            if (!grown_a){ oom = 1; break; }
                            accesses = grown_a;
                            access_capacity = next;
                        }
                        accesses[access_count].block = lb;
                        accesses[access_count].index = i;
                        accesses[access_count].is_store = is_store;
                        accesses[access_count].offset = offset;
                        accesses[access_count].value_vreg = is_store ? instruction->source1 : instruction->destination;
                        access_count++;
                        int field_found = 0;
                        int access_width = (instruction->int_value == 1 || instruction->int_value == 2) ? 1 : 8;
                        for (size_t fq = 0; fq < field_count; fq++){
                            if (fields[fq].offset == offset){
                                field_found = 1;
                                if (fields[fq].kind != instruction->kind || fields[fq].width != access_width)
                                    abort_loop = 1;
                            }
                        }
                        if (abort_loop)
                            break;
                        if (!field_found){
                            if (field_count == field_capacity){
                                size_t next = field_capacity ? field_capacity * 2 : 8;
                                FieldSlot *grown_f = realloc(fields, next * sizeof(*grown_f));
                                if (!grown_f){ oom = 1; break; }
                                fields = grown_f;
                                field_capacity = next;
                            }
                            fields[field_count].offset = offset;
                            fields[field_count].field_vreg = -1;
                            fields[field_count].kind = instruction->kind;
                            fields[field_count].width = access_width;
                            field_count++;
                        }
                    }
                }
                if (abort_loop || oom || !access_count || pointer_vreg < 0){
                    free(accesses);
                    free(fields);
                    free(in_loop);
                    continue;
                }
                /* Overlapping fields (unions, sub-word accesses
                 * into wider fields) would need byte-level
                 * coherence between field registers: reject. */
                for (size_t fa = 0; fa < field_count && !abort_loop; fa++){
                    for (size_t fb = fa + 1; fb < field_count; fb++){
                        int64_t a0 = fields[fa].offset;
                        int64_t a1 = a0 + fields[fa].width;
                        int64_t b0 = fields[fb].offset;
                        int64_t b1 = b0 + fields[fb].width;
                        if (a0 < b1 && b0 < a1)
                            abort_loop = 1;
                    }
                }
                /* Pointer must not be redefined in the loop, and
                 * exit blocks must be reachable only from the loop
                 * (outside successors) — returns inside the loop
                 * are handled in place. */
                for (size_t lb = 0; lb < nb && !abort_loop; lb++){
                    if (!in_loop[lb])
                        continue;
                    const MirBasicBlock *block = &function->blocks[lb];
                    for (size_t i = 0; i < block->instruction_count; i++)
                        if (block->instructions[i].destination == pointer_vreg)
                            abort_loop = 1;
                }
                typedef struct { size_t block; size_t index; int in_loop_block; } ExitSite;
                ExitSite *exits = NULL;
                size_t exit_count = 0;
                size_t exit_capacity = 0;
                if (!abort_loop){
                    for (size_t lb = 0; lb < nb && !abort_loop; lb++){
                        const MirBasicBlock *block = &function->blocks[lb];
                        for (size_t i = 0; i < block->instruction_count; i++){
                            if (block->instructions[i].op == MIR_RETURN && in_loop[lb]){
                                if (exit_count == exit_capacity){
                                    size_t next = exit_capacity ? exit_capacity * 2 : 8;
                                    ExitSite *grown_e = realloc(exits, next * sizeof(*grown_e));
                                    if (!grown_e){ oom = 1; abort_loop = 1; break; }
                                    exits = grown_e;
                                    exit_capacity = next;
                                }
                                exits[exit_count].block = lb;
                                exits[exit_count].index = i;
                                exits[exit_count].in_loop_block = 1;
                                exit_count++;
                            }
                        }
                        if (!in_loop[lb])
                            continue;
                        for (size_t s = 0; s < block->successor_count; s++){
                            int succ = fp_block_index(function, block->successor_ids[s]);
                            if (succ < 0 || in_loop[succ])
                                continue;
                            const MirBasicBlock *succ_block = &function->blocks[succ];
                            for (size_t pi = 0; pi < succ_block->predecessor_count; pi++){
                                int pred = fp_block_index(function, succ_block->predecessor_ids[pi]);
                                if (pred < 0 || !in_loop[pred])
                                    abort_loop = 1;
                            }
                            int dup = 0;
                            for (size_t e = 0; e < exit_count; e++)
                                if (!exits[e].in_loop_block && exits[e].block == (size_t)succ)
                                    dup = 1;
                            if (!dup && !abort_loop){
                                if (exit_count == exit_capacity){
                                    size_t next = exit_capacity ? exit_capacity * 2 : 8;
                                    ExitSite *grown_e = realloc(exits, next * sizeof(*grown_e));
                                    if (!grown_e){ oom = 1; abort_loop = 1; break; }
                                    exits = grown_e;
                                    exit_capacity = next;
                                }
                                exits[exit_count].block = (size_t)succ;
                                exits[exit_count].index = 0;
                                exits[exit_count].in_loop_block = 0;
                                exit_count++;
                            }
                        }
                    }
                }
                if (abort_loop || oom){
                    free(accesses);
                    free(fields);
                    free(exits);
                    free(in_loop);
                    continue;
                }
                /* Header-shape check for the load guard: header
                 * must end with CMP + BRANCH on the cmp result,
                 * cmp operands defined outside the loop (or
                 * parameters), cmp result used only by the branch.
                 * Without this shape we cannot clone the condition
                 * into the preheader, so promotion is rejected
                 * (zero-trip loops must never dereference). */
                int header_shape_ok = 0;
                {
                    const MirBasicBlock *hb = &function->blocks[header];
                    if (hb->instruction_count >= 2){
                        const MirInstruction *br = &hb->instructions[hb->instruction_count - 1];
                        const MirInstruction *cmp = &hb->instructions[hb->instruction_count - 2];
                        if (br->op == MIR_BRANCH && cmp->op == MIR_CMP &&
                            cmp->destination >= 0 && cmp->destination == br->source1 &&
                            cmp->argument_count == 0){
                            int srcs_ok = 1;
                            int cmp_srcs[2] = {cmp->source1, cmp->source2};
                            for (int o = 0; o < 2; o++){
                                int sv = cmp_srcs[o];
                                if (sv < 0)
                                    continue;
                                int is_param = 0;
                                for (size_t pi = 0; pi < function->parameter_count; pi++)
                                    if (function->parameters[pi].vreg == sv)
                                        is_param = 1;
                                if (!is_param && (sv > fp_max_vreg || def_block[sv] < 0 || in_loop[def_block[sv]]))
                                    srcs_ok = 0;
                            }
                            size_t cmp_uses = 0;
                            for (size_t ub = 0; ub < nb; ub++){
                                const MirBasicBlock *ublock = &function->blocks[ub];
                                for (size_t ui = 0; ui < ublock->instruction_count; ui++){
                                    const MirInstruction *u = &ublock->instructions[ui];
                                    if (u->source1 == cmp->destination || u->source2 == cmp->destination)
                                        cmp_uses++;
                                    for (size_t a = 0; a < u->argument_count; a++)
                                        if (u->arguments[a] == cmp->destination)
                                            cmp_uses++;
                                }
                            }
                            header_shape_ok = srcs_ok && cmp_uses == 1;
                        }
                    }
                }
                if (!header_shape_ok){
                    free(accesses);
                    free(fields);
                    free(exits);
                    free(in_loop);
                    continue;
                }
                /* Allocate field vregs and apply the transform. */
                {
                    int next_vreg = fp_max_vreg;
                    for (size_t fq = 0; fq < field_count; fq++)
                        fields[fq].field_vreg = ++next_vreg;
                    int clone_vreg = ++next_vreg;
                    int next_block_id = 0;
                    for (size_t b = 0; b < function->block_count; b++)
                        if (function->blocks[b].id >= next_block_id)
                            next_block_id = function->blocks[b].id + 1;
                    /* Guard block G: field loads, then jump header.
                     * Preheader evaluates a clone of the header
                     * condition and branches to G only when the
                     * loop will execute at least once, so zero-trip
                     * loops never dereference the pointer. */
                    int g_idx = fp_append_block(function, &next_block_id);
                    if (g_idx < 0)
                        oom = 1;
                    if (!oom){
                        int g_id = function->blocks[g_idx].id;
                        int header_id = function->blocks[header].id;
                        int pre_id = function->blocks[preheader].id;
                        /* G successor/predecessor wiring. */
                        {
                            int g_succ[1] = {header_id};
                            int g_pred[1] = {pre_id};
                            function->blocks[g_idx].immediate_dominator = pre_id;
                            if (!fp_set_successors(&function->blocks[g_idx], g_succ, 1))
                                oom = 1;
                            function->blocks[g_idx].predecessor_ids = malloc(sizeof(g_pred));
                            if (!function->blocks[g_idx].predecessor_ids)
                                oom = 1;
                            else {
                                memcpy(function->blocks[g_idx].predecessor_ids, g_pred, sizeof(g_pred));
                                function->blocks[g_idx].predecessor_count = 1;
                            }
                            if (!oom && !fp_add_predecessor(&function->blocks[header], g_id))
                                oom = 1;
                        }
                        /* Field loads into G. */
                        for (size_t fq = 0; fq < field_count && !oom; fq++){
                            int const_vreg = ++next_vreg;
                            int addr_vreg = ++next_vreg;
                            MirInstruction cinstr = fp_make_instr(MIR_CONST_INT, const_vreg, -1, -1, MIR_VALUE_INT);
                            cinstr.int_value = fields[fq].offset;
                            MirInstruction addinstr = fp_make_instr(MIR_ADD, addr_vreg, pointer_vreg, const_vreg, MIR_VALUE_INT);
                            MirInstruction loadinstr = fp_make_instr(MIR_LOAD_MEM, fields[fq].field_vreg, addr_vreg, -1, fields[fq].kind);
                            MirBasicBlock *g_block = &function->blocks[g_idx];
                            if (!fp_insert_before(g_block, g_block->instruction_count, &cinstr) ||
                                !fp_insert_before(g_block, g_block->instruction_count, &addinstr) ||
                                !fp_insert_before(g_block, g_block->instruction_count, &loadinstr))
                                oom = 1;
                        }
                        if (!oom){
                            MirInstruction jumpinstr = fp_make_instr(MIR_JUMP, -1, -1, -1, MIR_VALUE_INT);
                            jumpinstr.label_id = header_id;
                            if (!fp_insert_before(&function->blocks[g_idx], function->blocks[g_idx].instruction_count, &jumpinstr))
                                oom = 1;
                        }
                        /* Preheader: clone cmp + branch to G before
                         * its terminator jump to the header. */
                        if (!oom){
                            const MirInstruction *hb = &function->blocks[header].instructions[function->blocks[header].instruction_count - 2];
                            MirInstruction cmp_clone = *hb;
                            cmp_clone.destination = clone_vreg;
                            cmp_clone.name = NULL;
                            cmp_clone.arguments = NULL;
                            cmp_clone.argument_count = 0;
                            cmp_clone.argument_sizes = NULL;
                            cmp_clone.argument_classes = NULL;
                            MirInstruction branchinstr = fp_make_instr(MIR_BRANCH, -1, clone_vreg, -1, MIR_VALUE_INT);
                            branchinstr.label_id = g_id;
                            MirBasicBlock *pre = &function->blocks[preheader];
                            size_t insert_at = pre->instruction_count ? pre->instruction_count - 1 : 0;
                            if (!fp_insert_before(pre, insert_at, &cmp_clone) ||
                                !fp_insert_before(pre, insert_at + 1, &branchinstr))
                                oom = 1;
                            int pre_succ[2];
                            pre_succ[0] = g_id;
                            pre_succ[1] = header_id;
                            if (!oom && !fp_set_successors(&function->blocks[preheader], pre_succ, 2))
                                oom = 1;
                        }
                    }
                    if (!oom){
                        /* Rewrite loop accesses to field-register ops. */
                        for (size_t ai = 0; ai < access_count; ai++){
                            MirBasicBlock *block = &function->blocks[accesses[ai].block];
                            MirInstruction *instruction = &block->instructions[accesses[ai].index];
                            int fv = -1;
                            for (size_t fq = 0; fq < field_count; fq++)
                                if (fields[fq].offset == accesses[ai].offset)
                                    fv = fields[fq].field_vreg;
                            if (instruction->op == MIR_LOAD_MEM){
                                instruction->op = MIR_MOV;
                                instruction->source1 = fv;
                                instruction->source2 = -1;
                            } else {
                                instruction->op = MIR_MOV;
                                instruction->destination = fv;
                                instruction->source1 = accesses[ai].value_vreg;
                                instruction->source2 = -1;
                            }
                            free(instruction->name);
                            instruction->name = NULL;
                            instruction->slot_id = -1;
                            instruction->arguments = NULL;
                            instruction->argument_count = 0;
                        }
                        /* Dead address ADD removal: any ADD in loop
                         * blocks whose destination is now unused. */
                        for (size_t lb = 0; lb < nb; lb++){
                            if (!in_loop[lb])
                                continue;
                            MirBasicBlock *block = &function->blocks[lb];
                            for (size_t i = block->instruction_count; i-- > 0;){
                                MirInstruction *instruction = &block->instructions[i];
                                if (instruction->op != MIR_ADD || instruction->destination < 0)
                                    continue;
                                int dv = instruction->destination;
                                int used = 0;
                                for (size_t ub = 0; ub < nb && !used; ub++){
                                    const MirBasicBlock *ublock = &function->blocks[ub];
                                    for (size_t ui = 0; ui < ublock->instruction_count; ui++){
                                        const MirInstruction *u = &ublock->instructions[ui];
                                        if (u == instruction)
                                            continue;
                                        if (u->source1 == dv || u->source2 == dv)
                                            used = 1;
                                        for (size_t a = 0; a < u->argument_count && !used; a++)
                                            if (u->arguments[a] == dv)
                                                used = 1;
                                    }
                                }
                                if (!used){
                                    free(instruction->name);
                                    free(instruction->arguments);
                                    memmove(&block->instructions[i], &block->instructions[i + 1],
                                            (block->instruction_count - i - 1) * sizeof(*block->instructions));
                                    block->instruction_count--;
                                }
                            }
                        }
                        /* Guarded exit stores via block splits.
                         * In-loop returns: split once per block at
                         * the first return (later ones are dead). */
                        for (size_t e = 0; e < exit_count && !oom; e++){
                            if (exits[e].in_loop_block){
                                int dup = 0;
                                for (size_t e2 = 0; e2 < e; e2++)
                                    if (exits[e2].in_loop_block && exits[e2].block == exits[e].block)
                                        dup = 1;
                                if (dup)
                                    continue;
                            }
                            if (fp_split_block(function, exits[e].block,
                                               exits[e].in_loop_block ? exits[e].index : 0,
                                               clone_vreg, fields, field_count, pointer_vreg,
                                               &next_vreg, &next_block_id) != 0)
                                oom = 1;
                        }
                    }
                    fp_max_vreg = next_vreg;
                }
                free(accesses);
                free(fields);
                free(exits);
                free(in_loop);
                (void)oom;
            }
        }
        {
            size_t position = 0;
            for (size_t b = 0; b < function->block_count; b++){
                function->blocks[b].start_index = position;
                position += function->blocks[b].instruction_count;
                function->blocks[b].end_index = position;
            }
        }
    fp_done:
        free(def_counts);
        free(const_vals);
        free(const_ok);
        free(def_block);
        free(dom);
        free(next_dom);
        free(reachable);
        free(stack);
    }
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
    if (validated != MIR_ALLOC_OK) fprintf(stderr, "RWVAL=%d\n", (int)validated);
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
