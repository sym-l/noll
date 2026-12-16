/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x86_select.h"
#include "mir_liveness.h"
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
static X86Operand reg_operand(X86Reg reg, int width, int vreg, MirValueKind kind){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_REGISTER;
    operand.reg = reg;
    operand.width_bits = width;
    operand.virtual_register = vreg;
    operand.value_kind = kind;
    return operand;
}
static X86Operand imm_operand(int64_t value){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_IMMEDIATE;
    operand.reg = (X86Reg)-1;
    operand.base = (X86Reg)-1;
    operand.index = (X86Reg)-1;
    operand.width_bits = 64;
    operand.immediate = value;
    operand.virtual_register = -1;
    operand.value_kind = MIR_VALUE_INT;
    return operand;
}
static X86Operand float_operand(double value){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_IMMEDIATE;
    operand.reg = (X86Reg)-1;
    operand.base = (X86Reg)-1;
    operand.index = (X86Reg)-1;
    operand.width_bits = 128;
    operand.float_value = value;
    operand.virtual_register = -1;
    operand.value_kind = MIR_VALUE_FLOAT;
    return operand;
}
static X86Operand mem_operand(int slot_kind, int slot_id, int width, MirValueKind kind, const char *symbol){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_MEMORY;
    operand.reg = (X86Reg)-1;
    operand.base = X86_RBP;
    operand.index = (X86Reg)-1;
    operand.scale = 1;
    operand.displacement = 0;
    operand.slot_kind = slot_kind;
    operand.slot_id = slot_id;
    operand.symbol = copy_string(symbol);
    operand.width_bits = width;
    operand.virtual_register = -1;
    operand.value_kind = kind;
    return operand;
}
static X86Operand label_operand(int label){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_LABEL;
    operand.reg = (X86Reg)-1;
    operand.base = (X86Reg)-1;
    operand.index = (X86Reg)-1;
    operand.label_id = label;
    operand.virtual_register = -1;
    operand.value_kind = MIR_VALUE_INT;
    return operand;
}
static X86Instruction make_instruction(X86Mnemonic op, const MirAllocatedInstruction *source){
    X86Instruction instruction;
    memset(&instruction, 0, sizeof(instruction));
    instruction.op = op;
    instruction.line = source->line;
    instruction.column = source->column;
    instruction.function_id = -1;
    instruction.source_virtual_register = source->destination.virtual_register;
    instruction.source_alloc_op = source->op;
    for (size_t i = 0; i < 3; i++){
        instruction.operands[i].reg = (X86Reg)-1;
        instruction.operands[i].base = (X86Reg)-1;
        instruction.operands[i].index = (X86Reg)-1;
        instruction.operands[i].label_id = -1;
        instruction.operands[i].slot_id = -1;
        instruction.operands[i].virtual_register = -1;
    }
    return instruction;
}
static X86SelectStatus append_instruction(X86BasicBlock *block, const X86Instruction *instruction){
    if (block->instruction_count == SIZE_MAX / sizeof(*block->instructions))
        return X86_SELECT_OUT_OF_MEMORY;
    X86Instruction *next = realloc(block->instructions, (block->instruction_count + 1) * sizeof(*next));
    if (!next)
        return X86_SELECT_OUT_OF_MEMORY;
    block->instructions = next;
    block->instructions[block->instruction_count++] = *instruction;
    return X86_SELECT_OK;
}
static void instruction_dispose(X86Instruction *instruction){
    for (size_t i = 0; i < instruction->operand_count && i < 3; i++)
        free(instruction->operands[i].symbol);
    free(instruction->symbol);
    if (instruction->arguments){
        for (size_t a = 0; a < instruction->argument_count; a++)
            free(instruction->arguments[a].symbol);
        free(instruction->arguments);
        free(instruction->argument_sizes);
        free(instruction->argument_classes);
    }
}
static X86SelectStatus emit(X86BasicBlock *block, X86Instruction *instruction){
    X86SelectStatus status = append_instruction(block, instruction);
    if (status != X86_SELECT_OK)
        instruction_dispose(instruction);
    return status;
}
static int pool_contains(const MirRegisterPool *pool, int physical){
    for (size_t i = 0; i < pool->register_count; i++){
        if (pool->registers[i].id == physical)
            return 1;
    }
    return 0;
}
static X86SelectStatus translate_register(const MirRegisterPool *pool, const MirAllocatedOperand *operand, X86Operand *out){
    if (operand->kind != MIR_OPERAND_REGISTER)
        return X86_SELECT_INVALID_OPERAND;
    if (!x86_register_is_valid((X86Reg)operand->physical_register))
        return X86_SELECT_INVALID_OPERAND;
    if (pool && !pool_contains(pool, operand->physical_register))
        return X86_SELECT_INVALID_OPERAND;
    int expected_class = x86_class_for_kind(operand->value_kind);
    const X86RegisterInfo *info = x86_register_info((X86Reg)operand->physical_register);
    if (!info || (int)info->reg_class != expected_class)
        return X86_SELECT_INVALID_OPERAND;
    int width = operand->value_kind != MIR_VALUE_FLOAT ? 64 : 128;
    *out = reg_operand((X86Reg)operand->physical_register, width, operand->virtual_register, operand->value_kind);
    return X86_SELECT_OK;
}
typedef struct {
    int gp_scratch;
    int xmm_scratch;
    int *used_physical;
    size_t used_count;
    int *live_ids;
    size_t live_count;
    MirRegisterSet *live_before_all;
    MirRegisterSet *live_after_all;
    size_t live_total;
} ScratchInfo;
static void scratch_dispose(ScratchInfo *info){
    free(info->used_physical);
    free(info->live_ids);
    if (info->live_before_all){
        for (size_t i = 0; i < info->live_total; i++)
            free(info->live_before_all[i].registers);
        free(info->live_before_all);
    }
    if (info->live_after_all){
        for (size_t i = 0; i < info->live_total; i++)
            free(info->live_after_all[i].registers);
        free(info->live_after_all);
    }
    memset(info, 0, sizeof(*info));
}
static int live_set_contains(const MirRegisterSet *set, int vreg){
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
static int phys_mapped_vreg_live(const MirAllocatedFunction *function, int physical, const MirRegisterSet *before, const MirRegisterSet *after){
    for (size_t p = 0; p < function->parameter_count; p++){
        const MirAllocatedOperand *operand = &function->parameters[p].location;
        if (operand->kind == MIR_OPERAND_REGISTER && operand->physical_register == physical && operand->virtual_register >= 0 &&
            (live_set_contains(before, operand->virtual_register) || live_set_contains(after, operand->virtual_register)))
            return 1;
    }
    for (size_t b = 0; b < function->block_count; b++){
        for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
            const MirAllocatedInstruction *instruction = &function->blocks[b].instructions[i];
            const MirAllocatedOperand *operands[3] = {&instruction->destination, &instruction->source1, &instruction->source2};
            for (size_t o = 0; o < 3; o++){
                if (operands[o]->kind == MIR_OPERAND_REGISTER && operands[o]->physical_register == physical && operands[o]->virtual_register >= 0 &&
                    (live_set_contains(before, operands[o]->virtual_register) || live_set_contains(after, operands[o]->virtual_register)))
                    return 1;
            }
            for (size_t a = 0; a < instruction->argument_count; a++){
                if (instruction->arguments[a].kind == MIR_OPERAND_REGISTER && instruction->arguments[a].physical_register == physical && instruction->arguments[a].virtual_register >= 0 &&
                    (live_set_contains(before, instruction->arguments[a].virtual_register) || live_set_contains(after, instruction->arguments[a].virtual_register)))
                    return 1;
            }
        }
    }
    return 0;
}
static int choose_live_scratch(const MirAllocatedFunction *function, const MirRegisterPool *pool, const ScratchInfo *scratch, size_t instr_index, MirValueKind kind, const int *excluded, size_t excluded_count){
    if (kind == MIR_VALUE_BOOL)
        kind = MIR_VALUE_INT;
    if (!scratch->live_before_all || instr_index >= scratch->live_total){
        return -1;
    }
    const MirRegisterSet *before = &scratch->live_before_all[instr_index];
    const MirRegisterSet *after = &scratch->live_after_all[instr_index];
    {
        /* Reserved scratch registers: never allocated by the
         * default mapping, but liveness-checked here so custom
         * pools that do allocate them stay correct. */
        int reserved = kind == MIR_VALUE_FLOAT ? (int)X86_XMM15 : (int)X86_R11;
        int skip = 0;
        for (size_t e = 0; e < excluded_count; e++){
            if (excluded[e] == reserved)
                skip = 1;
        }
        if (!skip && !phys_mapped_vreg_live(function, reserved, before, after))
            return reserved;
    }
    for (size_t p = 0; p < pool->register_count; p++){
        if (pool->registers[p].kind != kind)
            continue;
        int physical = pool->registers[p].id;
        int skip = 0;
        for (size_t e = 0; e < excluded_count; e++){
            if (excluded[e] == physical)
                skip = 1;
        }
        if (skip)
            continue;
        if (!phys_mapped_vreg_live(function, physical, before, after))
            return physical;
    }
    return -1;
}
static void scratch_note(ScratchInfo *info, const MirAllocatedOperand *operand){
    if (operand->kind != MIR_OPERAND_REGISTER)
        return;
    for (size_t i = 0; i < info->used_count; i++){
        if (info->used_physical[i] == operand->physical_register)
            return;
    }
    info->used_physical[info->used_count++] = operand->physical_register;
}
static X86SelectStatus scratch_build(const MirAllocatedFunction *function, const MirRegisterPool *pool, ScratchInfo *info){
    memset(info, 0, sizeof(*info));
    info->gp_scratch = -1;
    info->xmm_scratch = -1;
    if (X86_REGISTER_COUNT > SIZE_MAX / sizeof(int))
        return X86_SELECT_OUT_OF_MEMORY;
    info->used_physical = malloc((X86_REGISTER_COUNT + 1) * sizeof(*info->used_physical));
    if (!info->used_physical)
        return X86_SELECT_OUT_OF_MEMORY;
    for (size_t p = 0; p < function->parameter_count; p++)
        scratch_note(info, &function->parameters[p].location);
    for (size_t b = 0; b < function->block_count; b++){
        for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
            const MirAllocatedInstruction *instruction = &function->blocks[b].instructions[i];
            scratch_note(info, &instruction->destination);
            scratch_note(info, &instruction->source1);
            scratch_note(info, &instruction->source2);
            for (size_t a = 0; a < instruction->argument_count; a++)
                scratch_note(info, &instruction->arguments[a]);
        }
    }
    for (size_t p = 0; p < pool->register_count; p++){
        int used = 0;
        for (size_t u = 0; u < info->used_count; u++){
            if (info->used_physical[u] == pool->registers[p].id)
                used = 1;
        }
        if (!used && pool->registers[p].kind == MIR_VALUE_INT && info->gp_scratch < 0)
            info->gp_scratch = pool->registers[p].id;
        if (!used && pool->registers[p].kind == MIR_VALUE_FLOAT && info->xmm_scratch < 0)
            info->xmm_scratch = pool->registers[p].id;
    }
    /* Liveness over virtual registers in the allocated form, used to
     * pick scratch registers that cannot clobber a live value. */
    {
        int *ids = NULL;
        size_t id_count = 0;
        X86SelectStatus live_status = X86_SELECT_OK;
        for (size_t p = 0; p < function->parameter_count && live_status == X86_SELECT_OK; p++){
            int vreg = function->parameters[p].location.virtual_register;
            if (vreg < 0)
                continue;
            /* collect via repeated scan below */
            (void)vreg;
        }
        /* Collect all virtual registers mentioned by operands. */
        size_t total = 0;
        for (size_t b = 0; b < function->block_count; b++)
            total += function->blocks[b].instruction_count;
        info->live_total = total;
        /* simple collection */
        {
            size_t cap = 64;
            ids = malloc(cap * sizeof(*ids));
            if (!ids)
                live_status = X86_SELECT_OUT_OF_MEMORY;
            for (size_t iter = 0; iter < 2 && live_status == X86_SELECT_OK; iter++){
                for (size_t p = 0; p < function->parameter_count; p++){
                    int vreg = function->parameters[p].location.virtual_register;
                    if (vreg < 0)
                        continue;
                    if (id_count == cap){
                        cap *= 2;
                        int *next = realloc(ids, cap * sizeof(*ids));
                        if (!next){ live_status = X86_SELECT_OUT_OF_MEMORY; break; }
                        ids = next;
                    }
                    ids[id_count++] = vreg;
                }
                for (size_t b = 0; b < function->block_count; b++){
                    for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                        const MirAllocatedInstruction *instruction = &function->blocks[b].instructions[i];
                        const MirAllocatedOperand *operands[3] = {&instruction->destination, &instruction->source1, &instruction->source2};
                        for (size_t o = 0; o < 3; o++){
                            if (operands[o]->virtual_register < 0)
                                continue;
                            if (id_count == cap){
                                cap *= 2;
                                int *next = realloc(ids, cap * sizeof(*ids));
                                if (!next){ live_status = X86_SELECT_OUT_OF_MEMORY; break; }
                                ids = next;
                            }
                            ids[id_count++] = operands[o]->virtual_register;
                        }
                        for (size_t a = 0; a < instruction->argument_count; a++){
                            if (instruction->arguments[a].virtual_register < 0)
                                continue;
                            if (id_count == cap){
                                cap *= 2;
                                int *next = realloc(ids, cap * sizeof(*ids));
                                if (!next){ live_status = X86_SELECT_OUT_OF_MEMORY; break; }
                                ids = next;
                            }
                            ids[id_count++] = instruction->arguments[a].virtual_register;
                        }
                    }
                    if (live_status != X86_SELECT_OK)
                        break;
                }
                break;
            }
        }
        if (live_status == X86_SELECT_OK && id_count > 1){
            /* insertion sort is fine for these sizes via qsort substitute: use simple sort */
            for (size_t a = 1; a < id_count; a++){
                int value = ids[a];
                size_t b = a;
                while (b > 0 && ids[b - 1] > value){
                    ids[b] = ids[b - 1];
                    b--;
                }
                ids[b] = value;
            }
        }
        size_t unique_ids = 0;
        for (size_t i = 0; i < id_count; i++){
            if (i == 0 || ids[i] != ids[i - 1])
                ids[unique_ids++] = ids[i];
        }
        id_count = unique_ids;
        info->live_ids = ids;
        info->live_count = id_count;
        if (live_status == X86_SELECT_OK && total){
            info->live_before_all = calloc(total, sizeof(*info->live_before_all));
            info->live_after_all = calloc(total, sizeof(*info->live_after_all));
            if (!info->live_before_all || !info->live_after_all)
                live_status = X86_SELECT_OUT_OF_MEMORY;
        }
        if (live_status == X86_SELECT_OK && function->block_count && id_count){
            size_t words = (id_count + 63) / 64;
            size_t block_count = function->block_count;
            unsigned long long *use_bits = calloc(block_count * words, sizeof(*use_bits));
            unsigned long long *def_bits = calloc(block_count * words, sizeof(*def_bits));
            unsigned long long *live_in = calloc(block_count * words, sizeof(*live_in));
            unsigned long long *live_out = calloc(block_count * words, sizeof(*live_out));
            unsigned long long *defined = calloc(words, sizeof(*defined));
            unsigned long long *scratch_bits = calloc(words, sizeof(*scratch_bits));
            unsigned char *reachable = calloc(block_count, sizeof(*reachable));
            size_t *stack = malloc(block_count * sizeof(*stack));
            unsigned char *in_stack = calloc(block_count, sizeof(*in_stack));
            if (!use_bits || !def_bits || !live_in || !live_out || !defined || !scratch_bits || !reachable || !stack || !in_stack)
                live_status = X86_SELECT_OUT_OF_MEMORY;
            /* column lookup linear */
            for (size_t b = 0; b < block_count && live_status == X86_SELECT_OK; b++){
                memset(defined, 0, words * sizeof(*defined));
                for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                    const MirAllocatedInstruction *instruction = &function->blocks[b].instructions[i];
                    const MirAllocatedOperand *uses[3] = {&instruction->source1, &instruction->source2, NULL};
                    /* RELOAD defines a temp (not a vreg definition); SPILL_STORE uses one. Normal dest defines. */
                    int is_reload = instruction->op == MIR_ALLOC_RELOAD;
                    int is_spill_store = instruction->op == MIR_ALLOC_SPILL_STORE;
                    for (size_t u = 0; u < 2; u++){
                        int vreg = uses[u]->virtual_register;
                        if (vreg < 0)
                            continue;
                        int col = -1;
                        for (size_t c = 0; c < id_count; c++) if (ids[c] == vreg) col = (int)c;
                        if (col >= 0 && !(defined[col / 64] >> (col % 64) & 1ULL))
                            use_bits[b * words + col / 64] |= 1ULL << (col % 64);
                    }
                    for (size_t a = 0; a < instruction->argument_count; a++){
                        int vreg = instruction->arguments[a].virtual_register;
                        if (vreg < 0)
                            continue;
                        int col = -1;
                        for (size_t c = 0; c < id_count; c++) if (ids[c] == vreg) col = (int)c;
                        if (col >= 0 && !(defined[col / 64] >> (col % 64) & 1ULL))
                            use_bits[b * words + col / 64] |= 1ULL << (col % 64);
                    }
                    if (is_spill_store){
                        int vreg = instruction->source1.virtual_register;
                        if (vreg >= 0){
                            int col = -1;
                            for (size_t c = 0; c < id_count; c++) if (ids[c] == vreg) col = (int)c;
                            if (col >= 0 && !(defined[col / 64] >> (col % 64) & 1ULL))
                                use_bits[b * words + col / 64] |= 1ULL << (col % 64);
                        }
                    }
                    if (!is_reload && !is_spill_store && instruction->destination.virtual_register >= 0){
                        int vreg = instruction->destination.virtual_register;
                        int col = -1;
                        for (size_t c = 0; c < id_count; c++) if (ids[c] == vreg) col = (int)c;
                        if (col >= 0){
                            def_bits[b * words + col / 64] |= 1ULL << (col % 64);
                            defined[col / 64] |= 1ULL << (col % 64);
                        }
                    }
                }
            }
            if (live_status == X86_SELECT_OK){
                size_t depth = 0;
                stack[depth++] = 0;
                reachable[0] = 1;
                while (depth){
                    size_t current = stack[--depth];
                    const MirAllocatedBlock *blk = &function->blocks[current];
                    for (size_t s2 = 0; s2 < blk->successor_count; s2++){
                        size_t target = (size_t)blk->successor_ids[s2];
                        if (!reachable[target]){
                            reachable[target] = 1;
                            stack[depth++] = target;
                        }
                    }
                }
                depth = 0;
                for (size_t b = 0; b < block_count; b++){
                    if (reachable[b]){
                        stack[depth++] = b;
                        in_stack[b] = 1;
                    }
                }
                unsigned long long *out_bits = calloc(words, sizeof(*out_bits));
                unsigned long long *in_bits = calloc(words, sizeof(*in_bits));
                if (!out_bits || !in_bits)
                    live_status = X86_SELECT_OUT_OF_MEMORY;
                while (depth && live_status == X86_SELECT_OK){
                    size_t b = stack[--depth];
                    in_stack[b] = 0;
                    const MirAllocatedBlock *blk = &function->blocks[b];
                    memset(out_bits, 0, words * sizeof(*out_bits));
                    for (size_t s2 = 0; s2 < blk->successor_count; s2++){
                        size_t target = (size_t)blk->successor_ids[s2];
                        if (reachable[target]){
                            for (size_t w = 0; w < words; w++)
                                out_bits[w] |= live_in[target * words + w];
                        }
                    }
                    memcpy(in_bits, &use_bits[b * words], words * sizeof(*in_bits));
                    for (size_t w = 0; w < words; w++)
                        in_bits[w] |= out_bits[w] & ~def_bits[b * words + w];
                    if (memcmp(in_bits, &live_in[b * words], words * sizeof(*in_bits)) != 0 ||
                        memcmp(out_bits, &live_out[b * words], words * sizeof(*out_bits)) != 0){
                        memcpy(&live_in[b * words], in_bits, words * sizeof(*in_bits));
                        memcpy(&live_out[b * words], out_bits, words * sizeof(*out_bits));
                        for (size_t pr = 0; pr < blk->predecessor_count; pr++){
                            int pred = blk->predecessor_ids[pr];
                            if (pred < 0 || !reachable[pred] || in_stack[pred])
                                continue;
                            stack[depth++] = (size_t)pred;
                            in_stack[pred] = 1;
                        }
                    }
                }
                free(out_bits);
                free(in_bits);
                /* params are live at entry */
                for (size_t p = 0; p < function->parameter_count; p++){
                    int vreg = function->parameters[p].location.virtual_register;
                    if (vreg < 0)
                        continue;
                    for (size_t c = 0; c < id_count; c++){
                        if (ids[c] == vreg)
                            live_in[c / 64] |= 1ULL << (c % 64);
                    }
                }
                for (size_t b = 0; b < block_count && live_status == X86_SELECT_OK; b++){
                    if (!reachable[b])
                        continue;
                    const MirAllocatedBlock *blk = &function->blocks[b];
                    unsigned long long *current = calloc(words, sizeof(*current));
                    if (!current){
                        live_status = X86_SELECT_OUT_OF_MEMORY;
                        break;
                    }
                    memcpy(current, &live_out[b * words], words * sizeof(*current));
                    /* backward scan storing sets */
                    unsigned long long *tmp_after = calloc(words, sizeof(*tmp_after));
                    unsigned long long *tmp_before = calloc(words, sizeof(*tmp_before));
                    if (!tmp_after || !tmp_before){
                        free(current); free(tmp_after); free(tmp_before);
                        live_status = X86_SELECT_OUT_OF_MEMORY;
                        break;
                    }
                    for (size_t rev = 0; rev < blk->instruction_count; rev++){
                        size_t i = blk->instruction_count - 1 - rev;
                        const MirAllocatedInstruction *instruction = &blk->instructions[i];
                        size_t global_index = blk->start_index + i;
                        memcpy(tmp_after, current, words * sizeof(*tmp_after));
                        memcpy(tmp_before, current, words * sizeof(*tmp_before));
                        int is_reload = instruction->op == MIR_ALLOC_RELOAD;
                        int is_spill_store = instruction->op == MIR_ALLOC_SPILL_STORE;
                        if (!is_reload && !is_spill_store && instruction->destination.virtual_register >= 0){
                            int vreg = instruction->destination.virtual_register;
                            for (size_t c = 0; c < id_count; c++){
                                if (ids[c] == vreg)
                                    tmp_before[c / 64] &= ~(1ULL << (c % 64));
                            }
                        }
                        const MirAllocatedOperand *uses2[3] = {&instruction->source1, &instruction->source2, NULL};
                        for (size_t u = 0; u < 2; u++){
                            int vreg = uses2[u]->virtual_register;
                            if (vreg < 0)
                                continue;
                            for (size_t c = 0; c < id_count; c++){
                                if (ids[c] == vreg)
                                    tmp_before[c / 64] |= 1ULL << (c % 64);
                            }
                        }
                        for (size_t a = 0; a < instruction->argument_count; a++){
                            int vreg = instruction->arguments[a].virtual_register;
                            if (vreg < 0)
                                continue;
                            for (size_t c = 0; c < id_count; c++){
                                if (ids[c] == vreg)
                                    tmp_before[c / 64] |= 1ULL << (c % 64);
                            }
                        }
                        if (is_spill_store && instruction->source1.virtual_register >= 0){
                            int vreg = instruction->source1.virtual_register;
                            for (size_t c = 0; c < id_count; c++){
                                if (ids[c] == vreg)
                                    tmp_before[c / 64] |= 1ULL << (c % 64);
                            }
                            /* spill store does not define the vreg home */
                        }
                        if (is_reload){
                            /* reload dest temp is not a vreg definition;
                             * its source spill operand is a use */
                            int vreg = instruction->source1.virtual_register;
                            if (vreg >= 0){
                                for (size_t c = 0; c < id_count; c++){
                                    if (ids[c] == vreg)
                                        tmp_before[c / 64] |= 1ULL << (c % 64);
                                }
                            }
                        }
                        MirRegisterSet *before_set = &info->live_before_all[global_index];
                        MirRegisterSet *after_set = &info->live_after_all[global_index];
                        size_t bc = 0, ac = 0;
                        for (size_t c = 0; c < id_count; c++){
                            if ((tmp_before[c / 64] >> (c % 64)) & 1ULL) bc++;
                            if ((tmp_after[c / 64] >> (c % 64)) & 1ULL) ac++;
                        }
                        if (bc){
                            before_set->registers = malloc(bc * sizeof(int));
                            if (!before_set->registers){ live_status = X86_SELECT_OUT_OF_MEMORY; }
                            else {
                                size_t n = 0;
                                for (size_t c = 0; c < id_count; c++) if ((tmp_before[c / 64] >> (c % 64)) & 1ULL) before_set->registers[n++] = ids[c];
                                before_set->register_count = bc;
                            }
                        }
                        if (ac){
                            after_set->registers = malloc(ac * sizeof(int));
                            if (!after_set->registers){ live_status = X86_SELECT_OUT_OF_MEMORY; }
                            else {
                                size_t n = 0;
                                for (size_t c = 0; c < id_count; c++) if ((tmp_after[c / 64] >> (c % 64)) & 1ULL) after_set->registers[n++] = ids[c];
                                after_set->register_count = ac;
                            }
                        }
                        memcpy(current, tmp_before, words * sizeof(*current));
                        if (live_status != X86_SELECT_OK) break;
                    }
                    free(current);
                    free(tmp_after);
                    free(tmp_before);
                }
            }
            free(use_bits); free(def_bits); free(live_in); free(live_out);
            free(defined); free(scratch_bits); free(reachable); free(stack); free(in_stack);
        }
        if (live_status != X86_SELECT_OK){
            scratch_dispose(info);
            return live_status;
        }
    }
    return X86_SELECT_OK;
}
static int phys_used_by_other_vreg(const MirAllocatedFunction *function, int physical, int exclude_a, int exclude_b, int exclude_c){
    for (size_t p = 0; p < function->parameter_count; p++){
        const MirAllocatedOperand *operand = &function->parameters[p].location;
        if (operand->kind == MIR_OPERAND_REGISTER && operand->physical_register == physical &&
            operand->virtual_register != exclude_a && operand->virtual_register != exclude_b && operand->virtual_register != exclude_c)
            return 1;
    }
    for (size_t b = 0; b < function->block_count; b++){
        for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
            const MirAllocatedInstruction *instruction = &function->blocks[b].instructions[i];
            const MirAllocatedOperand *operands[3] = {&instruction->destination, &instruction->source1, &instruction->source2};
            for (size_t o = 0; o < 3; o++){
                if (operands[o]->kind == MIR_OPERAND_REGISTER && operands[o]->physical_register == physical &&
                    operands[o]->virtual_register != exclude_a && operands[o]->virtual_register != exclude_b && operands[o]->virtual_register != exclude_c)
                    return 1;
            }
            for (size_t a = 0; a < instruction->argument_count; a++){
                if (instruction->arguments[a].kind == MIR_OPERAND_REGISTER && instruction->arguments[a].physical_register == physical &&
                    instruction->arguments[a].virtual_register != exclude_a && instruction->arguments[a].virtual_register != exclude_b && instruction->arguments[a].virtual_register != exclude_c)
                    return 1;
            }
        }
    }
    return 0;
}
/* Dividend sign proof for the magic-division fast path: an
 * immediate >= 0, or a vreg whose every definition carries
 * known_nonneg from mir_analyze_nonneg (reload/spill staging
 * instructions are not definitions for this purpose). */
static int dividend_nonneg(const MirAllocatedFunction *function, const X86Operand *source1){
    if (source1->kind == X86_OPERAND_IMMEDIATE)
        return source1->immediate >= 0;
    if (source1->virtual_register < 0)
        return 0;
    int found = 0;
    for (size_t b = 0; b < function->block_count; b++){
        const MirAllocatedBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirAllocatedInstruction *instruction = &block->instructions[i];
            if (instruction->op == MIR_ALLOC_RELOAD || instruction->op == MIR_ALLOC_SPILL_STORE)
                continue;
            if (instruction->destination.virtual_register == source1->virtual_register &&
                instruction->destination.kind == MIR_OPERAND_REGISTER){
                found = 1;
                if (!instruction->known_nonneg)
                    return 0;
            }
        }
    }
    return found;
}
static int div_magic_params(int64_t divisor, uint64_t *magic_out, int *shift_out, uint64_t *abs_divisor_out, int *correction_out){
    if (divisor == 0 || divisor == 1 || divisor == -1 || divisor == INT64_MIN)
        return 0;
    uint64_t absolute = divisor > 0 ? (uint64_t)divisor : 0ULL - (uint64_t)divisor;
    int shift = 0;
    uint64_t remaining = absolute - 1;
    while (remaining > 1){
        remaining >>= 1;
        shift++;
    }
    int total_bits = 64 + shift;
    uint64_t dividend_hi = total_bits > 64 ? ((1ULL << (total_bits - 64)) - 1ULL) : 0;
    uint64_t dividend_lo = total_bits >= 64 ? ~0ULL : ((1ULL << total_bits) - 1ULL);
    uint64_t remainder = 0;
    uint64_t quotient_hi = 0;
    uint64_t quotient_lo = 0;
    for (int bit = 127; bit >= 0; bit--){
        int next_bit = bit >= 64 ? (int)((dividend_hi >> (bit - 64)) & 1ULL) : (int)((dividend_lo >> bit) & 1ULL);
        remainder = (remainder << 1) | (uint64_t)next_bit;
        if (remainder >= absolute){
            remainder -= absolute;
            if (bit >= 64)
                quotient_hi |= 1ULL << (bit - 64);
            else
                quotient_lo |= 1ULL << bit;
        }
    }
    if (quotient_hi != 0 || quotient_lo == ~0ULL)
        return 0;
    *magic_out = quotient_lo + 1;
    *shift_out = shift;
    *abs_divisor_out = absolute;
    /* The +1 correction after the unsigned multiply is only
     * needed when the estimate q0 = (|x|*M) >> (64+shift) can fall
     * one below the true quotient. With M = ceil(2^n/|d|),
     * n = 64+shift, and r = 2^n mod |d|, the estimate error is
     * |x|*(|d|-r)/(|d|*2^n) < 1, and it can only push a quotient
     * with fractional part (|d|-1)/|d| over the next integer when
     * |d|-r > 2^shift (for |x| <= 2^63, the signed dividend
     * domain). When r == 0 the multiply is exact. Verified
     * exhaustively on reduced-width analogues over the signed
     * domain and by randomized 64-bit differential checks. */
    {
        uint64_t rn = 1 % absolute;
        for (int i = 0; i < total_bits; i++)
            rn = (rn * 2) % absolute;
        if (correction_out)
            *correction_out = !(rn == 0 || absolute - rn <= (1ULL << shift));
    }
    return 1;
}
static int allocated_const_int_value(const MirAllocatedFunction *function, int vreg, int64_t *value_out){
    size_t definitions = 0;
    size_t constants = 0;
    int64_t value = 0;
    if (vreg < 0)
        return 0;
    for (size_t b = 0; b < function->block_count; b++){
        const MirAllocatedBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirAllocatedInstruction *instruction = &block->instructions[i];
            if (instruction->destination.virtual_register != vreg)
                continue;
            definitions++;
            if (instruction->op == MIR_ALLOC_CONST_INT){
                constants++;
                value = instruction->int_value;
            }
        }
    }
    if (definitions != 1 || constants != 1)
        return 0;
    *value_out = value;
    return 1;
}
static X86SelectStatus emit_mov(X86BasicBlock *block, const MirAllocatedInstruction *source, X86Mnemonic op, X86Operand destination, X86Operand input){
    if (destination.kind == X86_OPERAND_REGISTER && input.kind == X86_OPERAND_REGISTER && destination.reg == input.reg)
        return X86_SELECT_OK;
    X86Instruction instruction = make_instruction(op, source);
    instruction.operands[0] = destination;
    instruction.operands[1] = input;
    instruction.operand_count = 2;
    instruction.width_bits = destination.width_bits;
    return emit(block, &instruction);
}
static X86SelectStatus emit_unary(X86BasicBlock *block, const MirAllocatedInstruction *source, X86Mnemonic op, X86Operand destination){
    X86Instruction instruction = make_instruction(op, source);
    instruction.operands[0] = destination;
    instruction.operand_count = 1;
    instruction.width_bits = destination.width_bits;
    return emit(block, &instruction);
}
static X86SelectStatus emit_binary_reg(X86BasicBlock *block, const MirAllocatedInstruction *source, X86Mnemonic op, X86Operand destination, X86Operand input){
    X86Instruction instruction = make_instruction(op, source);
    instruction.operands[0] = destination;
    instruction.operands[1] = input;
    instruction.operand_count = 2;
    instruction.width_bits = destination.width_bits;
    return emit(block, &instruction);
}
static X86Mnemonic setcc_for_cmp(BinaryOp op, int floating){
    switch (op){
    case BINARY_EQ: return X86_SETE;
    case BINARY_NE: return X86_SETNE;
    case BINARY_LT: return floating ? X86_SETB : X86_SETL;
    case BINARY_LE: return floating ? X86_SETBE : X86_SETLE;
    case BINARY_GT: return floating ? X86_SETA : X86_SETG;
    default: return floating ? X86_SETAE : X86_SETGE;
    }
}
static X86Mnemonic jcc_for_cmp(BinaryOp op, int floating){
    switch (op){
    case BINARY_EQ: return X86_JE;
    case BINARY_NE: return X86_JNE;
    case BINARY_LT: return floating ? X86_JB : X86_JL;
    case BINARY_LE: return floating ? X86_JBE : X86_JLE;
    case BINARY_GT: return floating ? X86_JA : X86_JG;
    default: return floating ? X86_JAE : X86_JGE;
    }
}
/* Detects the pattern CMP -> ITOF -> BRANCH in consecutive allocated
 * instructions of one reachable block, where the ITOF result is used
 * only by the branch (its vreg is not live after the branch). The CMP
 * selection emits xor/setcc/movzx after the compare itself; none of
 * those touch the flags, and CVTSI2SD does not either, so at the
 * branch the flags still hold the compare result and the branch can
 * jump directly on the compare condition instead of materializing
 * the 0.0/1.0 conversion and comparing against zero. The condition
 * codes are exactly the setcc predicates the CMP already used, so
 * float unordered (NaN) behaviour is unchanged. */
static int cmp_itof_branch_fusion(const MirAllocatedFunction *function, const ScratchInfo *scratch, size_t branch_index, X86Mnemonic *jcc){
    if (!scratch->live_after_all || branch_index >= scratch->live_total)
        return 0;
    for (size_t b = 0; b < function->block_count; b++){
        const MirAllocatedBlock *block = &function->blocks[b];
        if (branch_index < block->start_index || branch_index >= block->start_index + block->instruction_count)
            continue;
        if (!block->reachable)
            return 0;
        size_t local = branch_index - block->start_index;
        if (local < 2)
            return 0;
        const MirAllocatedInstruction *cmp = &block->instructions[local - 2];
        const MirAllocatedInstruction *itof = &block->instructions[local - 1];
        const MirAllocatedInstruction *branch = &block->instructions[local];
        if (cmp->op != MIR_ALLOC_CMP || itof->op != MIR_ALLOC_ITOF || branch->op != MIR_ALLOC_BRANCH)
            return 0;
        if (cmp->destination.kind != MIR_OPERAND_REGISTER || itof->destination.kind != MIR_OPERAND_REGISTER ||
            itof->source1.kind != MIR_OPERAND_REGISTER || branch->source1.kind != MIR_OPERAND_REGISTER)
            return 0;
        int cmp_vreg = cmp->destination.virtual_register;
        int cond_vreg = itof->destination.virtual_register;
        if (cmp_vreg < 0 || cond_vreg < 0 || itof->source1.virtual_register != cmp_vreg ||
            branch->source1.virtual_register != cond_vreg)
            return 0;
        if (live_set_contains(&scratch->live_after_all[branch_index], cond_vreg))
            return 0;
        *jcc = jcc_for_cmp(cmp->binary_op, cmp->source1.value_kind == MIR_VALUE_FLOAT);
        return 1;
    }
    return 0;
}
static X86Mnemonic invert_jcc(X86Mnemonic jcc){
    switch (jcc){
    case X86_JE: return X86_JNE;
    case X86_JNE: return X86_JE;
    case X86_JL: return X86_JGE;
    case X86_JGE: return X86_JL;
    case X86_JLE: return X86_JG;
    case X86_JG: return X86_JLE;
    case X86_JB: return X86_JAE;
    case X86_JAE: return X86_JB;
    case X86_JBE: return X86_JA;
    case X86_JA: return X86_JBE;
    default: return jcc;
    }
}
/* Detects CMP -> BRANCH and CMP -> NOT -> BRANCH patterns ending at
 * the branch instruction with global allocated index branch_index,
 * where the comparison result is used only by that branch (not live
 * after it). Direct conditional-jump emission then replaces
 * xor/setcc/movzx materialization plus test/jne: the CMP case emits
 * only the compare, the NOT case (if any) emits nothing, and the
 * BRANCH case emits the (possibly inverted) jcc on the flags the
 * compare left. Float predicates use jcc_for_cmp with the floating
 * condition codes, which are exactly the predicates the existing
 * setcc materialization used, so unordered/NaN behaviour is
 * unchanged. */
/* Pair validation: the CMP at cmp_index fuses with the BRANCH at
 * branch_index (same block, adjacent or with one NOT between) when
 * the comparison result is used only by that branch. Checking the
 * cmp index explicitly matters: a CMP feeding another CMP that
 * fuses with the branch must still materialize its result. */
static int cmp_branch_fusion_pair(const MirAllocatedFunction *function, const ScratchInfo *scratch, size_t cmp_index, size_t branch_index, X86Mnemonic *jcc){
    if (!scratch->live_after_all || branch_index >= scratch->live_total || cmp_index >= branch_index)
        return 0;
    for (size_t b = 0; b < function->block_count; b++){
        const MirAllocatedBlock *block = &function->blocks[b];
        if (cmp_index < block->start_index || cmp_index >= block->start_index + block->instruction_count)
            continue;
        if (!block->reachable)
            return 0;
        size_t cmp_local = cmp_index - block->start_index;
        size_t branch_local = branch_index - block->start_index;
        if (branch_local != cmp_local + 1 && branch_local != cmp_local + 2)
            return 0;
        if (branch_local >= block->instruction_count)
            return 0;
        const MirAllocatedInstruction *cmp = &block->instructions[cmp_local];
        const MirAllocatedInstruction *branch = &block->instructions[branch_local];
        if (cmp->op != MIR_ALLOC_CMP || branch->op != MIR_ALLOC_BRANCH)
            return 0;
        if (cmp->destination.kind != MIR_OPERAND_REGISTER || branch->source1.kind != MIR_OPERAND_REGISTER)
            return 0;
        int cmp_vreg = cmp->destination.virtual_register;
        int branch_vreg = branch->source1.virtual_register;
        if (cmp_vreg < 0 || branch_vreg < 0)
            return 0;
        int floating = cmp->source1.value_kind == MIR_VALUE_FLOAT;
        if (branch_local == cmp_local + 1){
            if (branch_vreg != cmp_vreg)
                return 0;
            if (live_set_contains(&scratch->live_after_all[branch_index], cmp_vreg))
                return 0;
            *jcc = jcc_for_cmp(cmp->binary_op, floating);
            return 1;
        }
        {
            const MirAllocatedInstruction *not_instr = &block->instructions[cmp_local + 1];
            if (not_instr->op != MIR_ALLOC_NOT)
                return 0;
            if (not_instr->destination.kind != MIR_OPERAND_REGISTER ||
                not_instr->source1.kind != MIR_OPERAND_REGISTER ||
                not_instr->destination.virtual_register != branch_vreg ||
                not_instr->source1.virtual_register != cmp_vreg ||
                not_instr->destination.value_kind == MIR_VALUE_FLOAT)
                return 0;
            if (live_set_contains(&scratch->live_after_all[branch_index], branch_vreg) ||
                live_set_contains(&scratch->live_after_all[branch_index], cmp_vreg))
                return 0;
            *jcc = invert_jcc(jcc_for_cmp(cmp->binary_op, floating));
            return 1;
        }
    }
    return 0;
}
static int cmp_branch_fusion(const MirAllocatedFunction *function, const ScratchInfo *scratch, size_t branch_index, X86Mnemonic *jcc){
    return cmp_branch_fusion_pair(function, scratch, branch_index - 1, branch_index, jcc) ||
           (branch_index >= 2 && cmp_branch_fusion_pair(function, scratch, branch_index - 2, branch_index, jcc));
}
static X86SelectStatus emit_two_address(const MirAllocatedFunction *function, const MirRegisterPool *pool, const ScratchInfo *scratch, size_t instr_index, X86BasicBlock *block, const MirAllocatedInstruction *input, X86Mnemonic op, X86Operand destination, X86Operand source1, X86Operand source2){
    if (destination.reg == source2.reg && source1.reg != destination.reg && source1.virtual_register != source2.virtual_register){
        int gp_scratch = choose_live_scratch(function, pool, scratch, instr_index, destination.value_kind, (int[]){destination.reg, source1.reg, source2.reg}, 3);
        if (gp_scratch < 0){
            /* No scratch: park source2 below rsp, load destination
             * from source1, then operate against the stack slot. */
            X86Operand stack_slot;
            memset(&stack_slot, 0, sizeof(stack_slot));
            stack_slot.kind = X86_OPERAND_MEMORY;
            stack_slot.reg = (X86Reg)-1;
            stack_slot.base = X86_RSP;
            stack_slot.index = (X86Reg)-1;
            stack_slot.scale = 1;
            stack_slot.width_bits = destination.width_bits;
            stack_slot.virtual_register = source2.virtual_register;
            stack_slot.value_kind = destination.value_kind;
            X86Instruction sub = make_instruction(X86_SUB, input);
            sub.operands[0] = reg_operand(X86_RSP, 64, -1, MIR_VALUE_INT);
            sub.operands[1].kind = X86_OPERAND_IMMEDIATE;
            sub.operands[1].reg = (X86Reg)-1;
            sub.operands[1].base = (X86Reg)-1;
            sub.operands[1].index = (X86Reg)-1;
            sub.operands[1].width_bits = 64;
            sub.operands[1].immediate = 8;
            sub.operands[1].virtual_register = -1;
            sub.operands[1].value_kind = MIR_VALUE_INT;
            sub.operand_count = 2;
            sub.width_bits = 64;
            X86SelectStatus status = emit(block, &sub);
            if (status == X86_SELECT_OK)
                status = emit_mov(block, input, destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, stack_slot, source2);
            if (status == X86_SELECT_OK)
                status = emit_mov(block, input, destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, destination, source1);
            if (status == X86_SELECT_OK)
                status = emit_binary_reg(block, input, op, destination, stack_slot);
            if (status == X86_SELECT_OK){
                X86Instruction add = make_instruction(X86_ADD, input);
                add.operands[0] = reg_operand(X86_RSP, 64, -1, MIR_VALUE_INT);
                add.operands[1] = sub.operands[1];
                add.operand_count = 2;
                add.width_bits = 64;
                status = emit(block, &add);
            }
            return status;
        }
        X86Operand scratch_op = reg_operand((X86Reg)gp_scratch, destination.width_bits, source2.virtual_register, destination.value_kind);
        X86SelectStatus status = emit_mov(block, input, destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, scratch_op, source2);
        if (status == X86_SELECT_OK)
            status = emit_mov(block, input, destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, destination, source1);
        if (status == X86_SELECT_OK)
            status = emit_binary_reg(block, input, op, destination, scratch_op);
        return status;
    }
    X86SelectStatus status = emit_mov(block, input, destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, destination, source1);
    if (status == X86_SELECT_OK)
        status = emit_binary_reg(block, input, op, destination, source2);
    return status;
}
typedef struct {
    int base_reg;
    int index_reg;
    int scale;
    int64_t displacement;
    int valid;
} MemFold;
static size_t block_vreg_defs(const MirAllocatedBlock *block, int vreg){
    size_t count = 0;
    for (size_t i = 0; i < block->instruction_count; i++){
        const MirAllocatedInstruction *instruction = &block->instructions[i];
        if (instruction->destination.kind == MIR_OPERAND_REGISTER && instruction->destination.virtual_register == vreg)
            count++;
    }
    return count;
}
static size_t block_vreg_uses(const MirAllocatedBlock *block, int vreg){
    size_t count = 0;
    for (size_t i = 0; i < block->instruction_count; i++){
        const MirAllocatedInstruction *instruction = &block->instructions[i];
        if (instruction->source1.virtual_register == vreg)
            count++;
        if (instruction->source2.virtual_register == vreg)
            count++;
        for (size_t a = 0; a < instruction->argument_count; a++){
            if (instruction->arguments[a].virtual_register == vreg)
                count++;
        }
    }
    return count;
}
static int block_def_between(const MirAllocatedBlock *block, int vreg, size_t from_exclusive, size_t to_exclusive){
    for (size_t i = from_exclusive + 1; i < to_exclusive && i < block->instruction_count; i++){
        const MirAllocatedInstruction *instruction = &block->instructions[i];
        if (instruction->destination.kind == MIR_OPERAND_REGISTER && instruction->destination.virtual_register == vreg)
            return 1;
    }
    return 0;
}
static int fold_const_value(const MirAllocatedFunction *function, const MirAllocatedOperand *operand, int64_t *value_out){
    if (operand->kind == MIR_OPERAND_IMMEDIATE_INT){
        *value_out = operand->int_value;
        return 1;
    }
    if (operand->kind == MIR_OPERAND_REGISTER)
        return allocated_const_int_value(function, operand->virtual_register, value_out);
    return 0;
}
/* Finds base + index*scale address patterns feeding a load/store
 * in this block and marks the mul/add instructions for skipping.
 * A scaled value may feed several folded addresses in the block;
 * its mul is skipped only when every use folds. */
static X86SelectStatus compute_mem_folds(const MirAllocatedFunction *function, const MirRegisterPool *pool,
                                         const MirAllocatedBlock *block, MemFold *folds, unsigned char *skip){
    size_t count = block->instruction_count;
    int *candidate_add = malloc((count ? count : 1) * sizeof(*candidate_add));
    int *mul_for_add = malloc((count ? count : 1) * sizeof(*mul_for_add));
    unsigned char *is_candidate_add = calloc(count ? count : 1, sizeof(*is_candidate_add));
    if (!candidate_add || !mul_for_add || !is_candidate_add){
        free(candidate_add);
        free(mul_for_add);
        free(is_candidate_add);
        return X86_SELECT_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < count; i++){
        candidate_add[i] = -1;
        mul_for_add[i] = -1;
    }
    for (size_t i = 0; i < count; i++){
        const MirAllocatedInstruction *instruction = &block->instructions[i];
        if (instruction->op != MIR_ALLOC_LOAD_MEM && instruction->op != MIR_ALLOC_STORE_MEM)
            continue;
        const MirAllocatedOperand *addr_op = instruction->op == MIR_ALLOC_LOAD_MEM ? &instruction->source1 : &instruction->source2;
        if (addr_op->kind != MIR_OPERAND_REGISTER || addr_op->virtual_register < 0)
            continue;
        int addr_vreg = addr_op->virtual_register;
        if (block_vreg_uses(block, addr_vreg) != 1 || block_vreg_defs(block, addr_vreg) != 1)
            continue;
        for (size_t j = 0; j < i; j++){
            const MirAllocatedInstruction *candidate = &block->instructions[j];
            if (candidate->op == MIR_ALLOC_ADD && candidate->destination.kind == MIR_OPERAND_REGISTER &&
                candidate->destination.virtual_register == addr_vreg){
                candidate_add[i] = (int)j;
                is_candidate_add[j] = 1;
            }
        }
    }
    for (size_t i = 0; i < count; i++){
        if (candidate_add[i] < 0)
            continue;
        size_t add_index = (size_t)candidate_add[i];
        const MirAllocatedInstruction *add = &block->instructions[add_index];
        const MirAllocatedOperand *orientations[2][2] = {
            {&add->source1, &add->source2},
            {&add->source2, &add->source1}
        };
        for (int o = 0; o < 2 && !folds[i].valid; o++){
            const MirAllocatedOperand *base_op = orientations[o][0];
            const MirAllocatedOperand *scaled_op = orientations[o][1];
            /* Constant-offset folding: ADD(base, const) feeding a
             * load/store becomes [base + disp] directly. The ADD
             * is skipped; the constant needs no register. Requires
             * the base register to survive untouched from the ADD
             * to the memory op (same clobber discipline as the
             * scaled form below). */
            {
                int64_t offset = 0;
                if (base_op->kind == MIR_OPERAND_REGISTER && base_op->virtual_register >= 0 &&
                    fold_const_value(function, scaled_op, &offset) &&
                    offset >= INT32_MIN && offset <= INT32_MAX &&
                    !block_def_between(block, base_op->virtual_register, add_index, i)){
                    X86Operand base_xop;
                    if (translate_register(pool, base_op, &base_xop) == X86_SELECT_OK){
                        /* Unlike the scaled form, the ADD's own
                         * destination may reuse the base register:
                         * folding keeps the base value intact for
                         * the load, which is exactly what later
                         * uses of the base require. */
                        int clobbered = 0;
                        for (size_t j = add_index + 1; j < i && !clobbered; j++){
                            const MirAllocatedInstruction *between = &block->instructions[j];
                            if (between->destination.kind == MIR_OPERAND_REGISTER &&
                                between->destination.physical_register == (int)base_xop.reg &&
                                between->destination.virtual_register != base_op->virtual_register)
                                clobbered = 1;
                        }
                        if (!clobbered){
                            folds[i].base_reg = (int)base_xop.reg;
                            folds[i].index_reg = -1;
                            folds[i].scale = 1;
                            folds[i].displacement = offset;
                            folds[i].valid = 1;
                            skip[add_index] = 1;
                            continue;
                        }
                    }
                }
            }
            if (base_op->kind != MIR_OPERAND_REGISTER || scaled_op->kind != MIR_OPERAND_REGISTER ||
                base_op->virtual_register < 0 || scaled_op->virtual_register < 0)
                continue;
            int base_vreg = base_op->virtual_register;
            int scaled_vreg = scaled_op->virtual_register;
            int index_vreg = -1;
            const MirAllocatedOperand *index_op_found = NULL;
            int scale = 1;
            size_t mul_index = 0;
            int have_mul = 0;
            if (block_vreg_defs(block, scaled_vreg) == 1){
                for (size_t j = 0; j < add_index; j++){
                    const MirAllocatedInstruction *candidate = &block->instructions[j];
                    if (candidate->destination.virtual_register == scaled_vreg && candidate->destination.kind == MIR_OPERAND_REGISTER &&
                        candidate->op == MIR_ALLOC_MUL){
                        mul_index = j;
                        have_mul = 1;
                    }
                }
                if (!have_mul)
                    continue;
                int scaled_uses_folded = 1;
                for (size_t u = 0; u < count; u++){
                    const MirAllocatedInstruction *user = &block->instructions[u];
                    int uses_scaling = user->source1.virtual_register == scaled_vreg || user->source2.virtual_register == scaled_vreg;
                    for (size_t a = 0; a < user->argument_count; a++){
                        if (user->arguments[a].virtual_register == scaled_vreg)
                            uses_scaling = 1;
                    }
                    if (uses_scaling && !is_candidate_add[u])
                        scaled_uses_folded = 0;
                }
                if (!scaled_uses_folded)
                    continue;
                const MirAllocatedInstruction *mul = &block->instructions[mul_index];
                const MirAllocatedOperand *mul_ops[2][2] = {
                    {&mul->source1, &mul->source2},
                    {&mul->source2, &mul->source1}
                };
                int matched = 0;
                for (int mo = 0; mo < 2 && !matched; mo++){
                    int64_t scale_value = 0;
                    if (!fold_const_value(function, mul_ops[mo][0], &scale_value))
                        continue;
                    if (scale_value != 1 && scale_value != 2 && scale_value != 4 && scale_value != 8)
                        continue;
                    if (mul_ops[mo][1]->kind != MIR_OPERAND_REGISTER || mul_ops[mo][1]->virtual_register < 0)
                        continue;
                    scale = (int)scale_value;
                    index_vreg = mul_ops[mo][1]->virtual_register;
                    index_op_found = mul_ops[mo][1];
                    matched = 1;
                }
                if (!matched)
                    continue;
                if (block_def_between(block, index_vreg, mul_index, i) ||
                    block_def_between(block, base_vreg, add_index, i))
                    continue;
            } else if (block_vreg_defs(block, scaled_vreg) == 0){
                int defined_by_mul_elsewhere = 0;
                for (size_t fb = 0; fb < function->block_count && !defined_by_mul_elsewhere; fb++){
                    const MirAllocatedBlock *fblock = &function->blocks[fb];
                    for (size_t fi = 0; fi < fblock->instruction_count; fi++){
                        const MirAllocatedInstruction *candidate = &fblock->instructions[fi];
                        if (candidate->op == MIR_ALLOC_MUL && candidate->destination.virtual_register == scaled_vreg)
                            defined_by_mul_elsewhere = 1;
                    }
                }
                if (defined_by_mul_elsewhere)
                    continue;
                index_vreg = scaled_vreg;
                index_op_found = scaled_op;
                scale = 1;
                have_mul = 0;
                if (block_def_between(block, base_vreg, add_index, i))
                    continue;
            } else {
                continue;
            }
            X86Operand base_xop;
            X86Operand index_xop;
            if (index_vreg < 0 || !index_op_found || translate_register(pool, base_op, &base_xop) != X86_SELECT_OK ||
                translate_register(pool, index_op_found, &index_xop) != X86_SELECT_OK)
                continue;
            if ((int)index_xop.reg == (int)X86_RSP)
                continue;
            /* The folded load reads base/index registers at the
             * load point, so neither the address computation nor
             * any intervening instruction may have overwritten
             * them by then. */
            {
                int add_dest_phys = add->destination.kind == MIR_OPERAND_REGISTER ? add->destination.physical_register : -1;
                /* allocated operands carry pool ids equal to X86Reg values */
                if (add_dest_phys == (int)base_xop.reg || add_dest_phys == (int)index_xop.reg)
                    continue;
                if (have_mul){
                    const MirAllocatedInstruction *mul = &block->instructions[mul_index];
                    int mul_dest_phys = mul->destination.kind == MIR_OPERAND_REGISTER ? mul->destination.physical_register : -1;
                    if (mul_dest_phys == (int)index_xop.reg)
                        continue;
                }
                int clobbered = 0;
                for (size_t j = mul_index + (have_mul ? 1 : 0); j < i && !clobbered; j++){
                    const MirAllocatedInstruction *between = &block->instructions[j];
                    if (between->destination.kind != MIR_OPERAND_REGISTER)
                        continue;
                    if (between->destination.physical_register == (int)index_xop.reg &&
                        between->destination.virtual_register != index_vreg)
                        clobbered = 1;
                    if (j > add_index && between->destination.physical_register == (int)base_xop.reg &&
                        between->destination.virtual_register != base_vreg)
                        clobbered = 1;
                }
                if (clobbered)
                    continue;
            }
            folds[i].base_reg = (int)base_xop.reg;
            folds[i].index_reg = (int)index_xop.reg;
            folds[i].scale = scale;
            folds[i].valid = 1;
            skip[add_index] = 1;
            if (have_mul)
                mul_for_add[add_index] = (int)mul_index;
        }
    }
    for (size_t i = 0; i < count; i++){
        if (mul_for_add[i] < 0)
            continue;
        size_t mul_index = (size_t)mul_for_add[i];
        int scaled_vreg = block->instructions[mul_index].destination.virtual_register;
        int all_folded = 1;
        for (size_t u = 0; u < count; u++){
            const MirAllocatedInstruction *user = &block->instructions[u];
            int uses_scaling = user->source1.virtual_register == scaled_vreg || user->source2.virtual_register == scaled_vreg;
            for (size_t a = 0; a < user->argument_count; a++){
                if (user->arguments[a].virtual_register == scaled_vreg)
                    uses_scaling = 1;
            }
            if (uses_scaling && !(is_candidate_add[u] && skip[u]))
                all_folded = 0;
        }
        if (all_folded){
            skip[mul_index] = 1;
            const MirAllocatedInstruction *mul = &block->instructions[mul_index];
            const MirAllocatedOperand *mul_ops[2] = {&mul->source1, &mul->source2};
            for (int oi = 0; oi < 2; oi++){
                if (mul_ops[oi]->kind != MIR_OPERAND_REGISTER || mul_ops[oi]->virtual_register < 0)
                    continue;
                int const_vreg = mul_ops[oi]->virtual_register;
                int64_t const_value = 0;
                if (!allocated_const_int_value(function, const_vreg, &const_value))
                    continue;
                if (block_vreg_uses(block, const_vreg) != 1)
                    continue;
                for (size_t j = 0; j < count; j++){
                    const MirAllocatedInstruction *candidate = &block->instructions[j];
                    if (candidate->op == MIR_ALLOC_CONST_INT && candidate->destination.virtual_register == const_vreg)
                        skip[j] = 1;
                }
            }
        }
    }
    free(candidate_add);
    free(mul_for_add);
    free(is_candidate_add);
    return X86_SELECT_OK;
}
static X86SelectStatus select_instruction(const MirAllocatedFunction *function, const MirRegisterPool *pool, const ScratchInfo *scratch, size_t instr_index, X86BasicBlock *out_block, const MirAllocatedInstruction *input, const MemFold *fold){
    X86SelectStatus status = X86_SELECT_OK;
    X86Operand destination;
    X86Operand source1;
    X86Operand source2;
    int have_destination = 0;
    int have_source1 = 0;
    int have_source2 = 0;
    if (input->destination.kind == MIR_OPERAND_REGISTER && input->destination.virtual_register >= 0 &&
        input->op != MIR_ALLOC_STORE && input->op != MIR_ALLOC_SPILL_STORE && input->op != MIR_ALLOC_BRANCH &&
        input->op != MIR_ALLOC_JUMP && input->op != MIR_ALLOC_RETURN){
        status = translate_register(pool, &input->destination, &destination);
        have_destination = status == X86_SELECT_OK;
    }
    if (status == X86_SELECT_OK && input->source1.kind == MIR_OPERAND_REGISTER && input->source1.virtual_register >= 0){
        status = translate_register(pool, &input->source1, &source1);
        have_source1 = status == X86_SELECT_OK;
    }
    if (status == X86_SELECT_OK && input->source2.kind == MIR_OPERAND_REGISTER && input->source2.virtual_register >= 0){
        status = translate_register(pool, &input->source2, &source2);
        have_source2 = status == X86_SELECT_OK;
    }
    if (status != X86_SELECT_OK)
        return status;
    (void)function;
    (void)have_destination;
    (void)have_source1;
    (void)have_source2;
    switch (input->op){
    case MIR_ALLOC_CONST_INT: {
        X86Instruction instruction = make_instruction(X86_MOV, input);
        instruction.operands[0] = destination;
        instruction.operands[1] = imm_operand(input->int_value);
        instruction.operand_count = 2;
        instruction.width_bits = 64;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_CONST_FLOAT: {
        X86Instruction instruction = make_instruction(X86_MOVSD, input);
        instruction.operands[0] = destination;
        instruction.operands[1] = float_operand(input->float_value);
        instruction.operand_count = 2;
        instruction.width_bits = 128;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_MOV:
        return emit_mov(out_block, input, input->destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, destination, source1);
    case MIR_ALLOC_RELOAD: {
        if (input->return_memory == 1){
            X86Instruction instruction = make_instruction(X86_MOV, input);
            instruction.operands[0] = destination;
            instruction.operands[1] = imm_operand(input->int_value);
            instruction.operand_count = 2;
            instruction.width_bits = 64;
            return emit(out_block, &instruction);
        }
        if (input->return_memory == 2){
            X86Instruction instruction = make_instruction(X86_MOVSD, input);
            instruction.operands[0] = destination;
            instruction.operands[1] = float_operand(input->float_value);
            instruction.operand_count = 2;
            instruction.width_bits = 128;
            return emit(out_block, &instruction);
        }
        X86Operand memory = mem_operand(X86_SLOT_SPILL, input->source1.spill_slot, destination.width_bits, destination.value_kind, NULL);
        if (!memory.symbol && input->source1.spill_slot >= 0 && 0)
            return X86_SELECT_OUT_OF_MEMORY;
        free(memory.symbol);
        memory.symbol = NULL;
        return emit_mov(out_block, input, destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, destination, memory);
    }
    case MIR_ALLOC_SPILL_STORE: {
        X86Operand memory = mem_operand(X86_SLOT_SPILL, input->destination.spill_slot, source1.width_bits, source1.value_kind, NULL);
        free(memory.symbol);
        memory.symbol = NULL;
        return emit_mov(out_block, input, source1.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, memory, source1);
    }
    case MIR_ALLOC_ADDR: {
        X86Operand memory = mem_operand(X86_SLOT_LOCAL, input->slot_id, 64, MIR_VALUE_INT, NULL);
        free(memory.symbol);
        memory.symbol = NULL;
        X86Instruction instruction = make_instruction(X86_LEA, input);
        instruction.operands[0] = destination;
        instruction.operands[1] = memory;
        instruction.operand_count = 2;
        instruction.width_bits = 64;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_LOAD_MEM: {
        X86Operand memory;
        memset(&memory, 0, sizeof(memory));
        memory.kind = X86_OPERAND_MEMORY;
        memory.reg = (X86Reg)-1;
        memory.base = source1.reg;
        memory.index = (X86Reg)-1;
        memory.scale = 1;
        memory.slot_kind = X86_SLOT_NONE;
        memory.slot_id = -1;
        memory.label_id = -1;
        memory.virtual_register = -1;
        memory.width_bits = destination.width_bits;
        memory.value_kind = destination.value_kind;
        if (fold && fold->valid){
            memory.base = (X86Reg)fold->base_reg;
            memory.index = (X86Reg)fold->index_reg;
            memory.scale = fold->scale;
            memory.displacement = fold->displacement;
        }
        if (input->int_value == 1 || input->int_value == 2){
            memory.width_bits = 8;
            return emit_mov(out_block, input, input->int_value == 1 ? X86_MOVSX : X86_MOVZX, destination, memory);
        }
        return emit_mov(out_block, input, destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, destination, memory);
    }
    case MIR_ALLOC_STORE_MEM: {
        X86Operand memory;
        memset(&memory, 0, sizeof(memory));
        memory.kind = X86_OPERAND_MEMORY;
        memory.reg = (X86Reg)-1;
        memory.base = source2.reg;
        memory.index = (X86Reg)-1;
        memory.scale = 1;
        memory.slot_kind = X86_SLOT_NONE;
        memory.slot_id = -1;
        memory.label_id = -1;
        memory.virtual_register = -1;
        memory.width_bits = source1.width_bits;
        memory.value_kind = source1.value_kind;
        if (fold && fold->valid){
            memory.base = (X86Reg)fold->base_reg;
            memory.index = (X86Reg)fold->index_reg;
            memory.scale = fold->scale;
            memory.displacement = fold->displacement;
        }
        if (input->int_value == 1 || input->int_value == 2)
            memory.width_bits = 8;
        return emit_mov(out_block, input, source1.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, memory, source1);
    }
    case MIR_ALLOC_LOAD: {
        X86Operand memory = mem_operand(X86_SLOT_LOCAL, input->slot_id, destination.width_bits, destination.value_kind, NULL);
        free(memory.symbol);
        memory.symbol = NULL;
        return emit_mov(out_block, input, destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, destination, memory);
    }
    case MIR_ALLOC_STORE: {
        X86Operand memory = mem_operand(X86_SLOT_LOCAL, input->slot_id, source1.width_bits, source1.value_kind, NULL);
        free(memory.symbol);
        memory.symbol = NULL;
        return emit_mov(out_block, input, source1.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, memory, source1);
    }
    case MIR_ALLOC_NEG:
        if (destination.value_kind != MIR_VALUE_FLOAT){
            status = emit_mov(out_block, input, X86_MOV, destination, source1);
            if (status == X86_SELECT_OK)
                status = emit_unary(out_block, input, X86_NEG, destination);
            return status;
        }
        status = emit_mov(out_block, input, X86_MOVSD, destination, source1);
        if (status == X86_SELECT_OK){
            X86Operand mask = mem_operand(X86_SLOT_NONE, -1, 128, MIR_VALUE_FLOAT, "__noll_sign_mask");
            if (!mask.symbol)
                return X86_SELECT_OUT_OF_MEMORY;
            status = emit_binary_reg(out_block, input, X86_XORPD, destination, mask);
        }
        return status;
    case MIR_ALLOC_NOT: {
        X86Mnemonic fused_jcc;
        if (destination.value_kind != MIR_VALUE_FLOAT &&
            cmp_branch_fusion_pair(function, scratch, instr_index - 1, instr_index + 1, &fused_jcc))
            return X86_SELECT_OK;
        if (destination.value_kind != MIR_VALUE_FLOAT){
            int gp_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT, (int[]){(int)source1.reg}, 1);
            if (gp_scratch < 0)
                return X86_SELECT_NO_TEMP_REGISTER;
            X86Operand scratch_op = reg_operand((X86Reg)gp_scratch, 32, -1, MIR_VALUE_INT);
            X86Operand scratch64 = reg_operand((X86Reg)gp_scratch, 64, -1, MIR_VALUE_INT);
            X86Instruction instruction = make_instruction(X86_XOR, input);
            instruction.operands[0] = scratch_op;
            instruction.operands[1] = scratch_op;
            instruction.operand_count = 2;
            instruction.width_bits = 32;
            status = emit(out_block, &instruction);
            if (status == X86_SELECT_OK){
                instruction = make_instruction(X86_TEST, input);
                instruction.operands[0] = source1;
                instruction.operands[1] = source1;
                instruction.operand_count = 2;
                instruction.width_bits = 64;
                status = emit(out_block, &instruction);
            }
            if (status == X86_SELECT_OK){
                X86Operand byte_op = reg_operand((X86Reg)gp_scratch, 8, -1, MIR_VALUE_INT);
                status = emit_unary(out_block, input, X86_SETE, byte_op);
            }
            if (status == X86_SELECT_OK)
                status = emit_mov(out_block, input, X86_MOV, destination, scratch64);
            return status;
        }
        {
            int gp_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT, NULL, 0);
            int xmm_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_FLOAT, (int[]){(int)source1.reg}, 1);
            if (gp_scratch < 0 || xmm_scratch < 0)
                return X86_SELECT_NO_TEMP_REGISTER;
            X86Operand zero_xmm = reg_operand((X86Reg)xmm_scratch, 128, -1, MIR_VALUE_FLOAT);
            X86Operand scratch32 = reg_operand((X86Reg)gp_scratch, 32, -1, MIR_VALUE_INT);
            X86Operand scratch8 = reg_operand((X86Reg)gp_scratch, 8, -1, MIR_VALUE_INT);
            status = emit_binary_reg(out_block, input, X86_XORPS, zero_xmm, zero_xmm);
            if (status == X86_SELECT_OK)
                status = emit_binary_reg(out_block, input, X86_XOR, scratch32, scratch32);
            if (status == X86_SELECT_OK)
                status = emit_binary_reg(out_block, input, X86_UCOMISD, source1, zero_xmm);
            if (status == X86_SELECT_OK)
                status = emit_unary(out_block, input, X86_SETE, scratch8);
            if (status == X86_SELECT_OK)
                status = emit_binary_reg(out_block, input, X86_CVTSI2SD, destination, scratch32);
            return status;
        }
    }
    case MIR_ALLOC_ADD:
    case MIR_ALLOC_SUB:
    case MIR_ALLOC_MUL:
    case MIR_ALLOC_AND:
    case MIR_ALLOC_OR:
        if (input->op == MIR_ALLOC_MUL && destination.value_kind != MIR_VALUE_FLOAT){
            /* Constant-multiplier strength reduction: lea for
             * 3/5/9, shl for powers of two, xor for 0, neg for -1.
             * The constant comes from an immediate operand or a
             * single-definition const vreg (allocated_const_int_value,
             * as in division). Same wrapping semantics: lea/shl
             * arithmetic is modulo 2^64 exactly like imul. */
            int64_t const_val = 0;
            int have_const = 0;
            X86Operand multiplicand = source1;
            if (source2.kind == MIR_OPERAND_IMMEDIATE_INT){
                const_val = source2.immediate;
                have_const = 1;
            } else if (source2.kind == MIR_OPERAND_REGISTER &&
                       allocated_const_int_value(function, source2.virtual_register, &const_val)){
                have_const = 1;
            } else if (source1.kind == MIR_OPERAND_IMMEDIATE_INT){
                const_val = source1.immediate;
                have_const = 1;
                multiplicand = source2;
            } else if (source1.kind == MIR_OPERAND_REGISTER &&
                       allocated_const_int_value(function, source1.virtual_register, &const_val)){
                have_const = 1;
                multiplicand = source2;
            }
            if (have_const && destination.kind == X86_OPERAND_REGISTER &&
                multiplicand.kind == X86_OPERAND_REGISTER){
                if (const_val == 0)
                    return emit_binary_reg(out_block, input, X86_XOR, destination, destination);
                if (const_val == 1)
                    return emit_mov(out_block, input, X86_MOV, destination, multiplicand);
                if (const_val == 3 || const_val == 5 || const_val == 9){
                    X86Operand mem = mem_operand(X86_SLOT_NONE, -1, 64, MIR_VALUE_INT, NULL);
                    mem.base = multiplicand.reg;
                    mem.index = multiplicand.reg;
                    mem.scale = (int)(const_val - 1);
                    mem.displacement = 0;
                    mem.virtual_register = multiplicand.virtual_register;
                    X86Instruction instruction = make_instruction(X86_LEA, input);
                    instruction.operands[0] = destination;
                    instruction.operands[1] = mem;
                    instruction.operand_count = 2;
                    instruction.width_bits = 64;
                    return emit(out_block, &instruction);
                }
                if (const_val > 0 && (const_val & (const_val - 1)) == 0){
                    int shift = 0;
                    while ((1LL << shift) < const_val)
                        shift++;
                    status = emit_mov(out_block, input, X86_MOV, destination, multiplicand);
                    if (status == X86_SELECT_OK){
                        X86Instruction instruction = make_instruction(X86_SHL, input);
                        instruction.operands[0] = destination;
                        instruction.operands[1] = imm_operand(shift);
                        instruction.operand_count = 2;
                        instruction.width_bits = 64;
                        status = emit(out_block, &instruction);
                    }
                    return status;
                }
                if (const_val == -1){
                    status = emit_mov(out_block, input, X86_MOV, destination, multiplicand);
                    if (status == X86_SELECT_OK)
                        status = emit_unary(out_block, input, X86_NEG, destination);
                    return status;
                }
            }
        }
        if (destination.value_kind == MIR_VALUE_FLOAT && (input->op == MIR_ALLOC_AND || input->op == MIR_ALLOC_OR)){
            int gp_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT, NULL, 0);
            int xmm_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_FLOAT, (int[]){(int)source1.reg, (int)source2.reg, (int)destination.reg}, 3);
            if (gp_scratch < 0 || xmm_scratch < 0)
                return X86_SELECT_NO_TEMP_REGISTER;
            X86Operand zero_xmm = reg_operand((X86Reg)xmm_scratch, 128, -1, MIR_VALUE_FLOAT);
            X86Operand scratch32 = reg_operand((X86Reg)gp_scratch, 32, -1, MIR_VALUE_INT);
            X86Operand scratch8 = reg_operand((X86Reg)gp_scratch, 8, -1, MIR_VALUE_INT);
            {
                X86Operand first = destination.reg == source2.reg ? source2 : source1;
                X86Operand second = destination.reg == source2.reg ? source1 : source2;
                status = emit_binary_reg(out_block, input, X86_XORPS, zero_xmm, zero_xmm);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_XOR, scratch32, scratch32);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_UCOMISD, first, zero_xmm);
                if (status == X86_SELECT_OK)
                    status = emit_unary(out_block, input, X86_SETNE, scratch8);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_CVTSI2SD, zero_xmm, scratch32);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_XORPS, destination, destination);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_XOR, scratch32, scratch32);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_UCOMISD, second, destination);
                if (status == X86_SELECT_OK)
                    status = emit_unary(out_block, input, X86_SETNE, scratch8);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_CVTSI2SD, destination, scratch32);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, input->op == MIR_ALLOC_AND ? X86_ANDPD : X86_ORPD, destination, zero_xmm);
            }
            return status;
        }
        if (destination.value_kind == MIR_VALUE_FLOAT){
            X86Mnemonic op = input->op == MIR_ALLOC_ADD ? X86_ADDSD : input->op == MIR_ALLOC_SUB ? X86_SUBSD : X86_MULSD;
            return emit_two_address(function, pool, scratch, instr_index, out_block, input, op, destination, source1, source2);
        }
        if (input->op == MIR_ALLOC_AND || input->op == MIR_ALLOC_OR){
            int gp_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT, (int[]){(int)source1.reg, (int)source2.reg, (int)destination.reg}, 3);
            if (gp_scratch < 0)
                return X86_SELECT_NO_TEMP_REGISTER;
            X86Operand scratch32 = reg_operand((X86Reg)gp_scratch, 32, -1, MIR_VALUE_INT);
            X86Operand scratch64 = reg_operand((X86Reg)gp_scratch, 64, -1, MIR_VALUE_INT);
            X86Operand scratch8 = reg_operand((X86Reg)gp_scratch, 8, -1, MIR_VALUE_INT);
            {
                X86Operand first = destination.reg == source2.reg ? source2 : source1;
                X86Operand second = destination.reg == source2.reg ? source1 : source2;
                X86Operand dest8 = reg_operand(destination.reg, 8, destination.virtual_register, MIR_VALUE_INT);
                X86Instruction instruction = make_instruction(X86_TEST, input);
                instruction.operands[0] = first;
                instruction.operands[1] = first;
                instruction.operand_count = 2;
                instruction.width_bits = 64;
                status = emit(out_block, &instruction);
                if (status == X86_SELECT_OK){
                    X86Instruction mov0 = make_instruction(X86_MOV, input);
                    mov0.operands[0] = destination;
                    mov0.operands[1] = imm_operand(0);
                    mov0.operand_count = 2;
                    mov0.width_bits = 64;
                    status = emit(out_block, &mov0);
                }
                if (status == X86_SELECT_OK)
                    status = emit_unary(out_block, input, X86_SETNE, dest8);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_XOR, scratch32, scratch32);
                if (status == X86_SELECT_OK){
                    X86Instruction test2 = make_instruction(X86_TEST, input);
                    test2.operands[0] = second;
                    test2.operands[1] = second;
                    test2.operand_count = 2;
                    test2.width_bits = 64;
                    status = emit(out_block, &test2);
                }
            }
            if (status == X86_SELECT_OK)
                status = emit_unary(out_block, input, X86_SETNE, scratch8);
            if (status == X86_SELECT_OK)
                status = emit_binary_reg(out_block, input, input->op == MIR_ALLOC_AND ? X86_AND : X86_OR, destination, scratch64);
            return status;
        }
        if ((input->op == MIR_ALLOC_ADD || input->op == MIR_ALLOC_SUB) &&
            destination.value_kind != MIR_VALUE_FLOAT &&
            destination.kind == X86_OPERAND_REGISTER){
            /* Add/subtract a small constant directly: one mov
             * (skipped when dest already holds source1) plus a
             * single imm-form add/sub, instead of materializing
             * the constant into a scratch register. */
            int64_t const_val = 0;
            int have_const = 0;
            X86Operand multiplicand = source1;
            if (source2.kind == MIR_OPERAND_IMMEDIATE_INT){
                const_val = source2.immediate;
                have_const = 1;
            } else if (source2.kind == MIR_OPERAND_REGISTER &&
                       allocated_const_int_value(function, source2.virtual_register, &const_val)){
                have_const = 1;
            } else if (input->op == MIR_ALLOC_ADD && source1.kind == MIR_OPERAND_IMMEDIATE_INT){
                const_val = source1.immediate;
                have_const = 1;
                multiplicand = source2;
            } else if (input->op == MIR_ALLOC_ADD && source1.kind == MIR_OPERAND_REGISTER &&
                       allocated_const_int_value(function, source1.virtual_register, &const_val)){
                have_const = 1;
                multiplicand = source2;
            }
            if (have_const && const_val >= INT32_MIN && const_val <= INT32_MAX &&
                (multiplicand.kind == X86_OPERAND_REGISTER || multiplicand.kind == X86_OPERAND_MEMORY)){
                if (destination.reg != multiplicand.reg || multiplicand.kind != X86_OPERAND_REGISTER)
                    status = emit_mov(out_block, input, X86_MOV, destination, multiplicand);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input,
                        input->op == MIR_ALLOC_ADD ? X86_ADD : X86_SUB,
                        destination, imm_operand(const_val));
                return status;
            }
        }
        return emit_two_address(function, pool, scratch, instr_index, out_block, input, input->op == MIR_ALLOC_ADD ? X86_ADD : input->op == MIR_ALLOC_SUB ? X86_SUB : X86_IMUL, destination, source1, source2);
    case MIR_ALLOC_MOD:
    case MIR_ALLOC_DIV: {
        if (destination.value_kind == MIR_VALUE_FLOAT && input->op == MIR_ALLOC_DIV){
            return emit_two_address(function, pool, scratch, instr_index, out_block, input, X86_DIVSD, destination, source1, source2);
        }
        int source1_vreg = input->source1.virtual_register;
        int dest_vreg = input->destination.virtual_register;
        {
            /* Division/remainder by a known constant uses a
             * magic multiply instead of idiv: with M = ceil(2^(64+s)/|d|)
             * and 2^s < |d|, mulhi(|x|, M) >> s is either the exact
             * unsigned quotient or one too large, corrected below. */
            int64_t divisor_const = 0;
            int have_const = 0;
            if (input->source2.kind == MIR_OPERAND_IMMEDIATE_INT){
                divisor_const = input->source2.int_value;
                have_const = 1;
            } else {
                have_const = allocated_const_int_value(function, input->source2.virtual_register, &divisor_const);
            }
            uint64_t magic = 0;
            uint64_t abs_divisor = 0;
            int magic_shift = 0;
            int magic_correction = 1;
            if (have_const && div_magic_params(divisor_const, &magic, &magic_shift, &abs_divisor, &magic_correction) &&
                !phys_used_by_other_vreg(function, X86_RAX, source1_vreg, input->source2.virtual_register, dest_vreg) &&
                !phys_used_by_other_vreg(function, X86_RDX, source1_vreg, input->source2.virtual_register, dest_vreg)){
                int t_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT,
                    (int[]){destination.reg, source1.reg, source2.reg, X86_RAX, X86_RDX}, 5);
                int s_scratch = t_scratch >= 0 ? choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT,
                    (int[]){destination.reg, source1.reg, source2.reg, X86_RAX, X86_RDX, t_scratch}, 6) : -1;
                int u_scratch = s_scratch >= 0 ? choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT,
                    (int[]){destination.reg, source1.reg, source2.reg, X86_RAX, X86_RDX, t_scratch, s_scratch}, 7) : -1;
                int w_scratch = u_scratch >= 0 ? choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT,
                    (int[]){destination.reg, source1.reg, source2.reg, X86_RAX, X86_RDX, t_scratch, s_scratch, u_scratch}, 8) : -1;
                if (t_scratch >= 0 && s_scratch >= 0 && u_scratch >= 0 && w_scratch >= 0){
                    X86Operand t_op = reg_operand((X86Reg)t_scratch, 64, -1, MIR_VALUE_INT);
                    X86Operand s_op = reg_operand((X86Reg)s_scratch, 64, -1, MIR_VALUE_INT);
                    X86Operand u_op = reg_operand((X86Reg)u_scratch, 64, -1, MIR_VALUE_INT);
                    X86Operand rax_op = reg_operand(X86_RAX, 64, -1, MIR_VALUE_INT);
                    X86Operand rdx_op = reg_operand(X86_RDX, 64, -1, MIR_VALUE_INT);
                    X86Operand w_op = reg_operand((X86Reg)w_scratch, 64, -1, MIR_VALUE_INT);
                    int64_t magic_bits;
                    int64_t abs_bits;
                    memcpy(&magic_bits, &magic, sizeof(magic_bits));
                    memcpy(&abs_bits, &abs_divisor, sizeof(abs_bits));
                    /* Dividend proved >= 0 (sign analysis): skip the
                     * sar/xor/sub absolute value (s stays 0) and the
                     * sign adjustments below that become no-ops. */
                    int dvd_nonneg = dividend_nonneg(function, &source1);
                    status = emit_mov(out_block, input, X86_MOV, t_op, source1);
                    if (status == X86_SELECT_OK && dvd_nonneg)
                        status = emit_binary_reg(out_block, input, X86_XOR,
                            reg_operand((X86Reg)s_scratch, 32, -1, MIR_VALUE_INT),
                            reg_operand((X86Reg)s_scratch, 32, -1, MIR_VALUE_INT));
                    if (status == X86_SELECT_OK && !dvd_nonneg)
                        status = emit_mov(out_block, input, X86_MOV, s_op, t_op);
                    if (status == X86_SELECT_OK && !dvd_nonneg){
                        X86Instruction shift_insn = make_instruction(X86_SAR, input);
                        shift_insn.operands[0] = s_op;
                        shift_insn.operands[1] = imm_operand(63);
                        shift_insn.operand_count = 2;
                        shift_insn.width_bits = 64;
                        status = emit(out_block, &shift_insn);
                    }
                    if (status == X86_SELECT_OK && !dvd_nonneg)
                        status = emit_binary_reg(out_block, input, X86_XOR, t_op, s_op);
                    if (status == X86_SELECT_OK && !dvd_nonneg)
                        status = emit_binary_reg(out_block, input, X86_SUB, t_op, s_op);
                    if (status == X86_SELECT_OK)
                        status = emit_mov(out_block, input, X86_MOV, rax_op, t_op);
                    if (status == X86_SELECT_OK)
                        status = emit_mov(out_block, input, X86_MOV, w_op, imm_operand(magic_bits));
                    if (status == X86_SELECT_OK){
                        X86Instruction mul_insn = make_instruction(X86_MUL, input);
                        mul_insn.operands[0] = w_op;
                        mul_insn.operand_count = 1;
                        mul_insn.width_bits = 64;
                        mul_insn.implicit_registers[mul_insn.implicit_count++] = X86_RAX;
                        mul_insn.implicit_registers[mul_insn.implicit_count++] = X86_RDX;
                        status = emit(out_block, &mul_insn);
                    }
                    if (status == X86_SELECT_OK && magic_shift > 0){
                        X86Instruction shift_insn = make_instruction(X86_SHR, input);
                        shift_insn.operands[0] = rdx_op;
                        shift_insn.operands[1] = imm_operand(magic_shift);
                        shift_insn.operand_count = 2;
                        shift_insn.width_bits = 64;
                        status = emit(out_block, &shift_insn);
                    }
                    if (status == X86_SELECT_OK && (magic_correction || input->op == MIR_ALLOC_MOD)){
                        status = emit_mov(out_block, input, X86_MOV, u_op, rdx_op);
                        if (status == X86_SELECT_OK)
                            status = emit_mov(out_block, input, X86_MOV, w_op, imm_operand(abs_bits));
                        if (status == X86_SELECT_OK)
                            status = emit_binary_reg(out_block, input, X86_IMUL, u_op, w_op);
                        if (status == X86_SELECT_OK)
                            status = emit_binary_reg(out_block, input, X86_SUB, t_op, u_op);
                        if (status == X86_SELECT_OK && magic_correction){
                            status = emit_binary_reg(out_block, input, X86_XOR, u_op, u_op);
                            if (status == X86_SELECT_OK)
                                status = emit_binary_reg(out_block, input, X86_CMP, t_op, w_op);
                            if (status == X86_SELECT_OK)
                                status = emit_unary(out_block, input, X86_SETAE, reg_operand((X86Reg)u_scratch, 8, -1, MIR_VALUE_INT));
                            if (status == X86_SELECT_OK)
                                status = emit_binary_reg(out_block, input, X86_ADD, rdx_op, u_op);
                        }
                    }
                    if (status == X86_SELECT_OK && input->op == MIR_ALLOC_MOD){
                        /* T holds the unsigned remainder before the
                         * quotient correction; adjust it, then apply
                         * the dividend's sign. Without a correction
                         * T already holds the exact remainder. */
                        if (magic_correction)
                            status = emit_binary_reg(out_block, input, X86_IMUL, u_op, w_op);
                        if (status == X86_SELECT_OK && magic_correction)
                            status = emit_binary_reg(out_block, input, X86_SUB, t_op, u_op);
                        if (status == X86_SELECT_OK && !dvd_nonneg)
                            status = emit_binary_reg(out_block, input, X86_XOR, t_op, s_op);
                        if (status == X86_SELECT_OK && !dvd_nonneg)
                            status = emit_binary_reg(out_block, input, X86_SUB, t_op, s_op);
                        if (status == X86_SELECT_OK)
                            status = emit_mov(out_block, input, X86_MOV, destination, t_op);
                    } else if (status == X86_SELECT_OK){
                        if (divisor_const < 0)
                            status = emit_unary(out_block, input, X86_NOT, s_op);
                        if (status == X86_SELECT_OK && !(dvd_nonneg && divisor_const >= 0))
                            status = emit_binary_reg(out_block, input, X86_XOR, rdx_op, s_op);
                        if (status == X86_SELECT_OK && !(dvd_nonneg && divisor_const >= 0))
                            status = emit_binary_reg(out_block, input, X86_SUB, rdx_op, s_op);
                        if (status == X86_SELECT_OK)
                            status = emit_mov(out_block, input, X86_MOV, destination, rdx_op);
                    }
                    return status;
                }
            }
        }
        if (phys_used_by_other_vreg(function, X86_RAX, source1_vreg, input->source2.virtual_register, dest_vreg) ||
            phys_used_by_other_vreg(function, X86_RDX, source1_vreg, input->source2.virtual_register, dest_vreg))
            return X86_SELECT_IMPLICIT_REGISTER_CONFLICT;
        X86Operand divisor = source2;
        if (source2.reg == X86_RAX || source2.reg == X86_RDX){
            int gp_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT, (int[]){(int)source1.reg, (int)source2.reg, X86_RAX, X86_RDX}, 4);
            if (gp_scratch < 0)
                return X86_SELECT_NO_TEMP_REGISTER;
            X86Operand scratch_op = reg_operand((X86Reg)gp_scratch, 64, source2.virtual_register, MIR_VALUE_INT);
            status = emit_mov(out_block, input, X86_MOV, scratch_op, source2);
            if (status != X86_SELECT_OK)
                return status;
            divisor = scratch_op;
        }
        if (source1.reg != X86_RAX){
            status = emit_mov(out_block, input, X86_MOV, reg_operand(X86_RAX, 64, source1_vreg, MIR_VALUE_INT), source1);
            if (status != X86_SELECT_OK)
                return status;
        }
        {
            X86Instruction instruction = make_instruction(X86_CQO, input);
            instruction.implicit_registers[instruction.implicit_count++] = X86_RDX;
            status = emit(out_block, &instruction);
        }
        if (status == X86_SELECT_OK){
            X86Instruction instruction = make_instruction(X86_IDIV, input);
            instruction.operands[0] = divisor;
            instruction.operand_count = 1;
            instruction.width_bits = 64;
            instruction.implicit_registers[instruction.implicit_count++] = X86_RAX;
            instruction.implicit_registers[instruction.implicit_count++] = X86_RDX;
            status = emit(out_block, &instruction);
        }
        {
            X86Reg result_reg = input->op == MIR_ALLOC_MOD ? X86_RDX : X86_RAX;
            if (status == X86_SELECT_OK && destination.reg != result_reg)
                status = emit_mov(out_block, input, X86_MOV, destination, reg_operand(result_reg, 64, input->op == MIR_ALLOC_MOD ? -1 : dest_vreg, MIR_VALUE_INT));
        }
        return status;
    }
    case MIR_ALLOC_TRUNC: {
        int width = (int)(input->int_value & 0xFF);
        int is_unsigned = (int)((input->int_value >> 8) & 1);
        X86Operand src = reg_operand(source1.reg, width, source1.virtual_register, MIR_VALUE_INT);
        X86Instruction instruction = make_instruction(is_unsigned ? X86_MOVZX : X86_MOVSX, input);
        if (width == 32 && !is_unsigned)
            instruction.op = X86_MOVSXD;
        instruction.operands[0] = destination;
        instruction.operands[1] = src;
        instruction.operand_count = 2;
        instruction.width_bits = 64;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_TRUNC32: {
        X86Operand src32 = reg_operand(source1.reg, 32, source1.virtual_register, MIR_VALUE_INT);
        X86Instruction instruction = make_instruction(X86_MOVSXD, input);
        instruction.operands[0] = destination;
        instruction.operands[1] = src32;
        instruction.operand_count = 2;
        instruction.width_bits = 64;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_BTOI:
        return emit_mov(out_block, input, X86_MOV, destination, source1);
    case MIR_ALLOC_ITOB: {
        X86Operand dest32 = reg_operand(destination.reg, 32, destination.virtual_register, MIR_VALUE_INT);
        X86Operand dest8 = reg_operand(destination.reg, 8, destination.virtual_register, MIR_VALUE_INT);
        X86Operand dest64 = reg_operand(destination.reg, 64, destination.virtual_register, MIR_VALUE_INT);
        status = emit_binary_reg(out_block, input, X86_XOR, dest32, dest32);
        if (status == X86_SELECT_OK){
            if (source1.value_kind == MIR_VALUE_FLOAT){
                int xmm_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_FLOAT, (int[]){(int)destination.reg, (int)source1.reg}, 2);
                if (xmm_scratch < 0)
                    return X86_SELECT_NO_TEMP_REGISTER;
                X86Operand zero_xmm = reg_operand((X86Reg)xmm_scratch, 128, -1, MIR_VALUE_FLOAT);
                status = emit_binary_reg(out_block, input, X86_XORPS, zero_xmm, zero_xmm);
                if (status == X86_SELECT_OK)
                    status = emit_binary_reg(out_block, input, X86_UCOMISD, source1, zero_xmm);
            } else {
                status = emit_binary_reg(out_block, input, X86_TEST, source1, source1);
            }
        }
        if (status == X86_SELECT_OK)
            status = emit_unary(out_block, input, X86_SETNE, dest8);
        if (status == X86_SELECT_OK){
            X86Instruction instruction = make_instruction(X86_MOVZX, input);
            instruction.operands[0] = dest64;
            instruction.operands[1] = dest32;
            instruction.operand_count = 2;
            instruction.width_bits = 64;
            status = emit(out_block, &instruction);
        }
        return status;
    }
    case MIR_ALLOC_POW: {
        X86Instruction instruction = make_instruction(X86_CALL, input);
        instruction.operands[0] = destination;
        instruction.operand_count = 1;
        instruction.function_id = -1;
        instruction.is_helper = 1;
        instruction.symbol = copy_string("noll_pow");
        if (!instruction.symbol)
            return X86_SELECT_OUT_OF_MEMORY;
        instruction.arguments = malloc(2 * sizeof(*instruction.arguments));
        if (!instruction.arguments){
            instruction_dispose(&instruction);
            return X86_SELECT_OUT_OF_MEMORY;
        }
        instruction.arguments[0] = source1;
        instruction.arguments[1] = source2;
        instruction.argument_count = 2;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_CMP: {
        int floating = source1.value_kind == MIR_VALUE_FLOAT;
        {
            X86Mnemonic fused_jcc;
            if (cmp_branch_fusion_pair(function, scratch, instr_index, instr_index + 1, &fused_jcc) ||
                cmp_branch_fusion_pair(function, scratch, instr_index, instr_index + 2, &fused_jcc)){
                /* Result is consumed only by the following branch:
                 * emit just the compare and let the branch jump on
                 * its flags. */
                return emit_binary_reg(out_block, input, floating ? X86_UCOMISD : X86_CMP, source1, source2);
            }
        }
        if (!floating && (destination.reg == source1.reg || destination.reg == source2.reg)){
            int gp_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_INT, (int[]){(int)destination.reg, (int)source1.reg, (int)source2.reg}, 3);
            if (gp_scratch < 0)
                return X86_SELECT_NO_TEMP_REGISTER;
            X86Operand scratch32 = reg_operand((X86Reg)gp_scratch, 32, destination.virtual_register, MIR_VALUE_INT);
            X86Operand scratch8 = reg_operand((X86Reg)gp_scratch, 8, destination.virtual_register, MIR_VALUE_INT);
            X86Operand scratch64 = reg_operand((X86Reg)gp_scratch, 64, destination.virtual_register, MIR_VALUE_INT);
            status = emit_binary_reg(out_block, input, X86_XOR, scratch32, scratch32);
            if (status == X86_SELECT_OK)
                status = emit_binary_reg(out_block, input, X86_CMP, source1, source2);
            if (status == X86_SELECT_OK)
                status = emit_unary(out_block, input, setcc_for_cmp(input->binary_op, 0), scratch8);
            if (status == X86_SELECT_OK){
                X86Instruction instruction = make_instruction(X86_MOVZX, input);
                instruction.operands[0] = scratch64;
                instruction.operands[1] = scratch32;
                instruction.operand_count = 2;
                instruction.width_bits = 64;
                status = emit(out_block, &instruction);
            }
            if (status == X86_SELECT_OK)
                status = emit_mov(out_block, input, X86_MOV, destination, scratch64);
            return status;
        }
        X86Operand dest32 = reg_operand(destination.reg, 32, destination.virtual_register, MIR_VALUE_INT);
        X86Operand dest8 = reg_operand(destination.reg, 8, destination.virtual_register, MIR_VALUE_INT);
        status = emit_binary_reg(out_block, input, X86_XOR, dest32, dest32);
        if (status == X86_SELECT_OK)
            status = emit_binary_reg(out_block, input, floating ? X86_UCOMISD : X86_CMP, source1, source2);
        if (status == X86_SELECT_OK)
            status = emit_unary(out_block, input, setcc_for_cmp(input->binary_op, floating), dest8);
        if (status == X86_SELECT_OK){
            X86Instruction instruction = make_instruction(X86_MOVZX, input);
            instruction.operands[0] = destination;
            instruction.operands[1] = dest32;
            instruction.operand_count = 2;
            instruction.width_bits = 64;
            status = emit(out_block, &instruction);
        }
        return status;
    }
    case MIR_ALLOC_FTOI:
        return emit_binary_reg(out_block, input, X86_CVTTSD2SI, destination, source1);
    case MIR_ALLOC_ITOF: {
        X86Mnemonic fused_jcc;
        if (cmp_itof_branch_fusion(function, scratch, instr_index + 1, &fused_jcc))
            return X86_SELECT_OK;
        return emit_binary_reg(out_block, input, X86_CVTSI2SD, destination, source1);
    }
    case MIR_ALLOC_STR_ADDR: {
        X86Instruction instruction = make_instruction(X86_LEA, input);
        X86Operand addr = mem_operand(X86_SLOT_NONE, -1, 64, MIR_VALUE_INT, NULL);
        free(addr.symbol);
        addr.symbol = NULL;
        addr.has_string = 1;
        addr.string_index = (int)input->int_value;
        instruction.operands[0] = destination;
        instruction.operands[1] = addr;
        instruction.operand_count = 2;
        instruction.width_bits = 64;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_FUNC_ADDR: {
        X86Instruction instruction = make_instruction(X86_LEA, input);
        X86Operand addr = mem_operand(X86_SLOT_NONE, -1, 64, MIR_VALUE_INT,
            input->function_id == -2 ? input->name : NULL);
        addr.function_address = 1;
        addr.label_id = input->function_id;
        instruction.operands[0] = destination;
        instruction.operands[1] = addr;
        instruction.operand_count = 2;
        instruction.width_bits = 64;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_INDIRECT_CALL:
    case MIR_ALLOC_CALL: {
        X86Instruction instruction = make_instruction(X86_CALL, input);
        instruction.operands[0] = destination;
        instruction.operand_count = 1;
        if (input->op == MIR_ALLOC_INDIRECT_CALL){
            instruction.operands[1] = source1;
            instruction.operand_count = 2;
        }
        instruction.function_id = input->function_id;
        instruction.is_helper = input->function_id == -1 && input->name && strcmp(input->name, "pow") == 0;
        if (input->function_id == -1 && input->name){
            size_t length = strlen(input->name);
            instruction.symbol = malloc(length + 6);
            if (instruction.symbol){
                memcpy(instruction.symbol, "noll_", 5);
                memcpy(instruction.symbol + 5, input->name, length + 1);
            }
        } else {
            instruction.symbol = copy_string(input->name);
        }
        if (input->name && !instruction.symbol)
            return X86_SELECT_OUT_OF_MEMORY;
        instruction.return_size = input->return_size;
        instruction.return_classes[0] = input->return_classes[0];
        instruction.return_classes[1] = input->return_classes[1];
        instruction.return_memory = input->return_memory;
        if (input->argument_sizes){
            instruction.argument_sizes = malloc(input->argument_count * sizeof(*instruction.argument_sizes));
            instruction.argument_classes = malloc(input->argument_count * 2 * sizeof(*instruction.argument_classes));
            if (!instruction.argument_sizes || !instruction.argument_classes){
                instruction_dispose(&instruction);
                return X86_SELECT_OUT_OF_MEMORY;
            }
            memcpy(instruction.argument_sizes, input->argument_sizes, input->argument_count * sizeof(*instruction.argument_sizes));
            memcpy(instruction.argument_classes, input->argument_classes, input->argument_count * 2 * sizeof(*instruction.argument_classes));
        }
        if (input->argument_count){
            instruction.arguments = malloc(input->argument_count * sizeof(*instruction.arguments));
            if (!instruction.arguments){
                instruction_dispose(&instruction);
                return X86_SELECT_OUT_OF_MEMORY;
            }
            for (size_t a = 0; a < input->argument_count; a++){
                status = translate_register(pool, &input->arguments[a], &instruction.arguments[a]);
                if (status != X86_SELECT_OK){
                    instruction.argument_count = a;
                    instruction_dispose(&instruction);
                    return status;
                }
            }
            instruction.argument_count = input->argument_count;
        }
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_JUMP: {
        X86Instruction instruction = make_instruction(X86_JMP, input);
        instruction.operands[0] = label_operand(input->label_id);
        instruction.operand_count = 1;
        return emit(out_block, &instruction);
    }
    case MIR_ALLOC_BRANCH: {
        X86Mnemonic fused_jcc;
        if (cmp_branch_fusion(function, scratch, instr_index, &fused_jcc)){
            X86Instruction instruction = make_instruction(fused_jcc, input);
            instruction.operands[0] = label_operand(input->label_id);
            instruction.operand_count = 1;
            return emit(out_block, &instruction);
        }
        if (cmp_itof_branch_fusion(function, scratch, instr_index, &fused_jcc)){
            X86Instruction instruction = make_instruction(fused_jcc, input);
            instruction.operands[0] = label_operand(input->label_id);
            instruction.operand_count = 1;
            return emit(out_block, &instruction);
        }
        if (source1.value_kind != MIR_VALUE_FLOAT){
            X86Instruction instruction = make_instruction(X86_TEST, input);
            instruction.operands[0] = source1;
            instruction.operands[1] = source1;
            instruction.operand_count = 2;
            instruction.width_bits = 64;
            status = emit(out_block, &instruction);
        } else {
            int xmm_scratch = choose_live_scratch(function, pool, scratch, instr_index, MIR_VALUE_FLOAT, (int[]){(int)source1.reg}, 1);
            if (xmm_scratch < 0)
                return X86_SELECT_NO_TEMP_REGISTER;
            X86Operand zero_xmm = reg_operand((X86Reg)xmm_scratch, 128, -1, MIR_VALUE_FLOAT);
            status = emit_binary_reg(out_block, input, X86_XORPS, zero_xmm, zero_xmm);
            if (status == X86_SELECT_OK)
                status = emit_binary_reg(out_block, input, X86_UCOMISD, source1, zero_xmm);
        }
        if (status == X86_SELECT_OK){
            X86Instruction instruction = make_instruction(X86_JNE, input);
            instruction.operands[0] = label_operand(input->label_id);
            instruction.operand_count = 1;
            status = emit(out_block, &instruction);
        }
        return status;
    }
    case MIR_ALLOC_RETURN: {
        X86Operand return_reg = source1.value_kind != MIR_VALUE_FLOAT ?
            reg_operand(X86_RAX, 64, source1.virtual_register, MIR_VALUE_INT) :
            reg_operand(X86_XMM0, 128, source1.virtual_register, MIR_VALUE_FLOAT);
        if (source1.reg != return_reg.reg){
            status = emit_mov(out_block, input, source1.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, return_reg, source1);
            if (status != X86_SELECT_OK)
                return status;
        }
        X86Instruction instruction = make_instruction(X86_RET, input);
        return emit(out_block, &instruction);
    }
    default:
        return X86_SELECT_UNSUPPORTED_OPERATION;
    }
}
static int const_use_folds_to_imm(const MirAllocatedFunction *function, const MirAllocatedInstruction *use, int const_vreg, int64_t const_val){
    (void)function;
    if (use->destination.kind != MIR_OPERAND_REGISTER)
        return 0;
    if (use->destination.value_kind == MIR_VALUE_FLOAT)
        return 0;
    int as_source1 = use->source1.virtual_register == const_vreg && use->source1.kind == MIR_OPERAND_REGISTER;
    int as_source2 = use->source2.virtual_register == const_vreg && use->source2.kind == MIR_OPERAND_REGISTER;
    if (use->op == MIR_ALLOC_ADD || use->op == MIR_ALLOC_SUB){
        if (const_val < INT32_MIN || const_val > INT32_MAX)
            return 0;
        if (as_source2)
            return use->source1.kind == MIR_OPERAND_REGISTER || use->source1.kind == MIR_OPERAND_SPILL;
        if (as_source1 && use->op == MIR_ALLOC_ADD)
            return use->source2.kind == MIR_OPERAND_REGISTER || use->source2.kind == MIR_OPERAND_SPILL;
        return 0;
    }
    if (use->op == MIR_ALLOC_MUL){
        const MirAllocatedOperand *other = NULL;
        if (as_source2)
            other = &use->source1;
        else if (as_source1)
            other = &use->source2;
        else
            return 0;
        if (other->kind != MIR_OPERAND_REGISTER)
            return 0;
        if (const_val == 0 || const_val == 1 || const_val == 3 || const_val == 5 || const_val == 9 || const_val == -1)
            return 1;
        return const_val > 0 && (const_val & (const_val - 1)) == 0;
    }
    return 0;
}
static X86SelectStatus select_function(const MirAllocatedFunction *function, const MirRegisterPool *pool, X86MachineFunction *out){
    memset(out, 0, sizeof(*out));
    out->id = function->id;
    out->lexical_parent_id = function->lexical_parent_id;
    out->return_kind = function->return_kind;
    out->return_size = function->return_size;
    out->return_is_aggregate = function->return_is_aggregate;
    out->name = copy_string(function->name);
    if (function->name && !out->name)
        return X86_SELECT_OUT_OF_MEMORY;
    ScratchInfo scratch;
    X86SelectStatus status = scratch_build(function, pool, &scratch);
    if (status != X86_SELECT_OK)
        return status;
    if (function->parameter_count){
        out->parameters = calloc(function->parameter_count, sizeof(*out->parameters));
        if (!out->parameters){
            scratch_dispose(&scratch);
            return X86_SELECT_OUT_OF_MEMORY;
        }
        out->parameter_count = function->parameter_count;
        for (size_t i = 0; i < function->parameter_count && status == X86_SELECT_OK; i++){
            X86MachineParameter *param = &out->parameters[i];
            param->vreg = function->parameters[i].vreg;
            param->variable_id = function->parameters[i].variable_id;
            param->kind = function->parameters[i].kind;
            param->size_bytes = function->parameters[i].size_bytes;
            param->is_aggregate = function->parameters[i].is_aggregate;
            param->name = copy_string(function->parameters[i].name);
            if (function->parameters[i].name && !param->name)
                status = X86_SELECT_OUT_OF_MEMORY;
            else if (function->parameters[i].location.kind == MIR_OPERAND_REGISTER)
                status = translate_register(pool, &function->parameters[i].location, &param->location);
            else if (function->parameters[i].location.kind == MIR_OPERAND_SPILL){
                param->location = mem_operand(X86_SLOT_SPILL, function->parameters[i].location.spill_slot, function->parameters[i].kind == MIR_VALUE_INT ? 64 : 128, function->parameters[i].kind, NULL);
                free(param->location.symbol);
                param->location.symbol = NULL;
            }
        }
        if (status != X86_SELECT_OK){
            scratch_dispose(&scratch);
            return status;
        }
    }
    if (function->capture_count){
        out->captures = malloc(function->capture_count * sizeof(*out->captures));
        if (!out->captures){
            scratch_dispose(&scratch);
            return X86_SELECT_OUT_OF_MEMORY;
        }
        memcpy(out->captures, function->captures, function->capture_count * sizeof(*out->captures));
        out->capture_count = function->capture_count;
    }
    if (function->slot_count){
        out->slots = calloc(function->slot_count, sizeof(*out->slots));
        if (!out->slots){
            scratch_dispose(&scratch);
            return X86_SELECT_OUT_OF_MEMORY;
        }
        out->slot_count = function->slot_count;
        for (size_t i = 0; i < function->slot_count && status == X86_SELECT_OK; i++){
            out->slots[i] = function->slots[i];
            out->slots[i].name = copy_string(function->slots[i].name);
            if (function->slots[i].name && !out->slots[i].name)
                status = X86_SELECT_OUT_OF_MEMORY;
        }
        if (status != X86_SELECT_OK){
            scratch_dispose(&scratch);
            return status;
        }
    }
    if (function->block_count){
        out->blocks = calloc(function->block_count, sizeof(*out->blocks));
        if (!out->blocks){
            scratch_dispose(&scratch);
            return X86_SELECT_OUT_OF_MEMORY;
        }
        out->block_count = function->block_count;
    }
    for (size_t b = 0; b < function->block_count && status == X86_SELECT_OK; b++){
        X86BasicBlock *out_block = &out->blocks[b];
        out_block->id = function->blocks[b].id;
        out_block->immediate_dominator = function->blocks[b].immediate_dominator;
        out_block->has_return = function->blocks[b].has_return;
        out_block->reachable = function->blocks[b].reachable;
        int *forward_map = NULL;
        if (function->slot_count){
            forward_map = malloc(function->slot_count * sizeof(*forward_map));
            if (!forward_map)
                status = X86_SELECT_OUT_OF_MEMORY;
        }
        for (size_t sl = 0; sl < function->slot_count; sl++)
            forward_map[sl] = -1;
        MemFold *folds = calloc(function->blocks[b].instruction_count ? function->blocks[b].instruction_count : 1, sizeof(*folds));
        unsigned char *skip = calloc(function->blocks[b].instruction_count ? function->blocks[b].instruction_count : 1, sizeof(*skip));
        if (!folds || !skip)
            status = X86_SELECT_OUT_OF_MEMORY;
        if (status == X86_SELECT_OK)
            status = compute_mem_folds(function, pool, &function->blocks[b], folds, skip);
        /* Skip materializing CONST_INTs in this block whose every
         * use is in this block, folds to an immediate/LEA pattern,
         * and is not consumed by a mem-folded instruction (folded
         * addressing still reads the operand registers). */
        for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
            const MirAllocatedInstruction *instruction = &function->blocks[b].instructions[i];
            if (instruction->op != MIR_ALLOC_CONST_INT ||
                instruction->destination.kind != MIR_OPERAND_REGISTER)
                continue;
            int vreg = instruction->destination.virtual_register;
            if (vreg <= 0)
                continue;
            int64_t const_val = 0;
            if (!allocated_const_int_value(function, vreg, &const_val))
                continue;
            int dead_const = 1;
            int any_use = 0;
            for (size_t b2 = 0; b2 < function->block_count && dead_const; b2++){
                const MirAllocatedBlock *block2 = &function->blocks[b2];
                for (size_t j = 0; j < block2->instruction_count && dead_const; j++){
                    const MirAllocatedInstruction *use = &block2->instructions[j];
                    int used = use->source1.virtual_register == vreg || use->source2.virtual_register == vreg;
                    for (size_t a = 0; a < use->argument_count && !used; a++)
                        used = use->arguments[a].virtual_register == vreg;
                    if (!used || use == instruction)
                        continue;
                    any_use = 1;
                    if (b2 != b){
                        dead_const = 0;
                        break;
                    }
                    if (folds[j].valid || skip[j]){
                        dead_const = 0;
                        break;
                    }
                    if (!const_use_folds_to_imm(function, use, vreg, const_val))
                        dead_const = 0;
                }
            }
            if (dead_const && any_use)
                skip[i] = 1;
        }
        for (size_t i = 0; i < function->blocks[b].instruction_count && status == X86_SELECT_OK; i++){
            const MirAllocatedInstruction *input = &function->blocks[b].instructions[i];
            int slot_index = -1;
            int is_capture_slot = 0;
            if (input->op == MIR_ALLOC_LOAD || input->op == MIR_ALLOC_STORE){
                for (size_t sl = 0; sl < function->slot_count; sl++){
                    if (function->slots[sl].slot_id == input->slot_id)
                        slot_index = (int)sl;
                }
                for (size_t c = 0; c < function->capture_count; c++){
                    if (function->captures[c].slot_id == input->slot_id)
                        is_capture_slot = 1;
                }
            }
            int forwarded = 0;
            if (input->op == MIR_ALLOC_LOAD && slot_index >= 0 && !is_capture_slot && forward_map &&
                forward_map[slot_index] >= 0 && input->destination.kind == MIR_OPERAND_REGISTER){
                X86Operand dest_op;
                status = translate_register(pool, &input->destination, &dest_op);
                if (status == X86_SELECT_OK){
                    X86Operand src_op = reg_operand((X86Reg)forward_map[slot_index], dest_op.width_bits, -1, dest_op.value_kind);
                    status = emit_mov(out_block, input, dest_op.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, dest_op, src_op);
                    forwarded = status == X86_SELECT_OK;
                }
            }
            if (!forwarded && !skip[i])
                status = select_instruction(function, pool, &scratch, function->blocks[b].start_index + i, out_block, input, &folds[i]);
            if (status == X86_SELECT_OK && forward_map){
                if (input->op == MIR_ALLOC_STORE_MEM){
                    /* A store through a pointer may alias any slot. */
                    for (size_t sl = 0; sl < function->slot_count; sl++)
                        forward_map[sl] = -1;
                } else if (input->op == MIR_ALLOC_STORE && slot_index >= 0 && !is_capture_slot && input->source1.kind == MIR_OPERAND_REGISTER){
                    forward_map[slot_index] = input->source1.physical_register;
                } else {
                    if (input->destination.kind == MIR_OPERAND_REGISTER && input->op != MIR_ALLOC_STORE &&
                        input->op != MIR_ALLOC_SPILL_STORE && input->op != MIR_ALLOC_BRANCH &&
                        input->op != MIR_ALLOC_JUMP && input->op != MIR_ALLOC_RETURN){
                        for (size_t sl = 0; sl < function->slot_count; sl++){
                            if (forward_map[sl] == input->destination.physical_register)
                                forward_map[sl] = -1;
                        }
                    }
                    if (input->op == MIR_ALLOC_CALL || input->op == MIR_ALLOC_INDIRECT_CALL){
                        for (size_t sl = 0; sl < function->slot_count; sl++){
                            if (forward_map[sl] < 0)
                                continue;
                            const X86RegisterInfo *info = x86_register_info((X86Reg)forward_map[sl]);
                            if (info && info->caller_saved)
                                forward_map[sl] = -1;
                        }
                    }
                }
            }
        }
        free(forward_map);
        free(folds);
        free(skip);
    }
    scratch_dispose(&scratch);
    if (status != X86_SELECT_OK)
        return status;
    size_t position = 0;
    for (size_t b = 0; b < out->block_count; b++){
        X86BasicBlock *block = &out->blocks[b];
        block->start_index = position;
        position += block->instruction_count;
        block->end_index = position;
        if (!block->instruction_count)
            return X86_SELECT_UNSUPPORTED_OPERATION;
        const X86Instruction *terminator = &block->instructions[block->instruction_count - 1];
        int successors[2];
        size_t count = 0;
        if (terminator->op == X86_JMP){
            successors[count++] = terminator->operands[0].label_id;
        } else if (terminator->op >= X86_JE && terminator->op <= X86_JAE){
            successors[count++] = terminator->operands[0].label_id;
            if ((int)b + 1 != terminator->operands[0].label_id)
                successors[count++] = (int)b + 1;
        } else if (terminator->op != X86_RET){
            return X86_SELECT_UNSUPPORTED_OPERATION;
        }
        if (count){
            block->successor_ids = malloc(count * sizeof(*block->successor_ids));
            if (!block->successor_ids)
                return X86_SELECT_OUT_OF_MEMORY;
            memcpy(block->successor_ids, successors, count * sizeof(*successors));
            block->successor_count = count;
        }
    }
    for (size_t b = 0; b < out->block_count; b++){
        X86BasicBlock *block = &out->blocks[b];
        for (size_t s = 0; s < block->successor_count; s++){
            int target = block->successor_ids[s];
            if (target < 0 || (size_t)target >= out->block_count)
                return X86_SELECT_INVALID_OPERAND;
            X86BasicBlock *target_block = &out->blocks[target];
            int *next = realloc(target_block->predecessor_ids, (target_block->predecessor_count + 1) * sizeof(*next));
            if (!next)
                return X86_SELECT_OUT_OF_MEMORY;
            target_block->predecessor_ids = next;
            target_block->predecessor_ids[target_block->predecessor_count++] = (int)b;
        }
    }
    return X86_SELECT_OK;
}
X86SelectStatus x86_select_module(const MirAllocatedModule *input, const MirRegisterPool *pool, X86MachineModule **out_module){
    if (out_module)
        *out_module = NULL;
    if (!input || !out_module)
        return X86_SELECT_INVALID_MODULE;
    if (!pool)
        return X86_SELECT_INVALID_POOL;
    if (pool->register_count && !pool->registers)
        return X86_SELECT_INVALID_POOL;
    for (size_t i = 0; i < pool->register_count; i++){
        if (!x86_register_is_valid((X86Reg)pool->registers[i].id))
            return X86_SELECT_INVALID_POOL;
    }
    X86MachineModule *result = calloc(1, sizeof(*result));
    if (!result)
        return X86_SELECT_OUT_OF_MEMORY;
    if (input->function_count){
        result->functions = calloc(input->function_count, sizeof(*result->functions));
        if (!result->functions){
            free(result);
            return X86_SELECT_OUT_OF_MEMORY;
        }
        result->function_count = input->function_count;
    }
    if (input->string_count){
        result->strings = calloc(input->string_count, sizeof(*result->strings));
        result->string_lengths = malloc(input->string_count * sizeof(*result->string_lengths));
        if (!result->strings || !result->string_lengths){
            x86_machine_free(result);
            return X86_SELECT_OUT_OF_MEMORY;
        }
        result->string_count = input->string_count;
        for (size_t i = 0; i < input->string_count; i++){
            result->strings[i] = malloc(input->string_lengths[i] ? input->string_lengths[i] : 1);
            if (!result->strings[i]){
                x86_machine_free(result);
                return X86_SELECT_OUT_OF_MEMORY;
            }
            memcpy(result->strings[i], input->strings[i], input->string_lengths[i]);
            result->string_lengths[i] = input->string_lengths[i];
        }
    }
    for (size_t i = 0; i < input->function_count; i++){
        X86SelectStatus status = select_function(&input->functions[i], pool, &result->functions[i]);
        if (status != X86_SELECT_OK){
            x86_machine_free(result);
            return status;
        }
    }
    X86MachineStatus validated = x86_machine_validate(result, pool);
    if (validated == X86_MACHINE_OUT_OF_MEMORY){
        x86_machine_free(result);
        return X86_SELECT_OUT_OF_MEMORY;
    }
    if (validated != X86_MACHINE_OK){
        x86_machine_free(result);
        return X86_SELECT_INVALID_OPERAND;
    }
    *out_module = result;
    return X86_SELECT_OK;
}
const char *x86_select_status_string(X86SelectStatus status){
    switch (status){
    case X86_SELECT_OK: return "ok";
    case X86_SELECT_INVALID_MODULE: return "invalid module";
    case X86_SELECT_INVALID_POOL: return "invalid pool";
    case X86_SELECT_INVALID_OPERAND: return "invalid operand";
    case X86_SELECT_UNSUPPORTED_OPERATION: return "unsupported operation";
    case X86_SELECT_IMPLICIT_REGISTER_CONFLICT: return "implicit register conflict";
    case X86_SELECT_NO_TEMP_REGISTER: return "no temporary register";
    case X86_SELECT_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
