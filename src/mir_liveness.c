/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mir_liveness.h"
#include "mir_validate.h"
static int compare_ints(const void *a, const void *b){
    int left = *(const int *)a;
    int right = *(const int *)b;
    return (left > right) - (left < right);
}
static MirLivenessStatus push_id(int **ids, size_t *count, size_t *capacity, int id){
    if (id < 0)
        return MIR_LIVENESS_OK;
    if (*count == *capacity){
        size_t next_capacity = *capacity ? *capacity * 2 : 16;
        if (next_capacity < *capacity || next_capacity > SIZE_MAX / sizeof(**ids))
            return MIR_LIVENESS_OUT_OF_MEMORY;
        int *next = realloc(*ids, next_capacity * sizeof(**ids));
        if (!next)
            return MIR_LIVENESS_OUT_OF_MEMORY;
        *ids = next;
        *capacity = next_capacity;
    }
    (*ids)[(*count)++] = id;
    return MIR_LIVENESS_OK;
}
static int instruction_definition(const MirInstruction *instruction){
    switch (instruction->op){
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
        return instruction->destination;
    default:
        return -1;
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
static int reg_column(const int *ids, size_t count, int id){
    if (!count)
        return -1;
    const int *found = bsearch(&id, ids, count, sizeof(*ids), compare_ints);
    return found ? (int)(found - ids) : -1;
}
static void bit_set(unsigned long long *bits, size_t column){
    bits[column / 64] |= 1ULL << (column % 64);
}
static int bit_test(const unsigned long long *bits, size_t column){
    return (int)((bits[column / 64] >> (column % 64)) & 1ULL);
}
static MirLivenessStatus set_from_bits(const unsigned long long *bits, const int *ids, size_t reg_count, MirRegisterSet *out){
    /* Sparse extraction: live sets are small compared to the
     * register count, so iterate set bits per word only. */
    static const int debruijn[64] = {
        0, 1, 59, 2, 60, 40, 54, 3, 61, 32, 49, 41, 55, 19, 35, 4,
        62, 52, 30, 33, 50, 12, 14, 42, 56, 16, 27, 20, 36, 23, 44, 5,
        63, 58, 39, 53, 31, 48, 18, 34, 51, 29, 11, 13, 15, 26, 22, 43,
        57, 38, 47, 17, 28, 10, 25, 21, 37, 46, 9, 24, 45, 8, 7, 6
    };
    memset(out, 0, sizeof(*out));
    size_t words = (reg_count + 63) / 64;
    size_t count = 0;
    for (size_t w = 0; w < words; w++){
        unsigned long long word = bits[w];
        while (word){
            word &= word - 1;
            count++;
        }
    }
    if (!count)
        return MIR_LIVENESS_OK;
    int *registers = malloc(count * sizeof(*registers));
    if (!registers)
        return MIR_LIVENESS_OUT_OF_MEMORY;
    size_t next = 0;
    for (size_t w = 0; w < words; w++){
        unsigned long long word = bits[w];
        while (word){
            unsigned long long low = word & (~word + 1ULL);
            int bit = debruijn[(low * 0x03F566ED27179461ULL) >> 58];
            word ^= low;
            size_t column = w * 64 + (size_t)bit;
            if (column < reg_count)
                registers[next++] = ids[column];
        }
    }
    out->registers = registers;
    out->register_count = next;
    return MIR_LIVENESS_OK;
}
static void register_set_free(MirRegisterSet *set){
    free(set->registers);
    set->registers = NULL;
    set->register_count = 0;
}
static void function_liveness_free(MirFunctionLiveness *function){
    if (function->registers){
        for (size_t i = 0; i < function->register_count; i++)
            free(function->registers[i].segments);
        free(function->registers);
    }
    if (function->blocks){
        for (size_t b = 0; b < function->block_count; b++){
            MirBlockLiveness *block = &function->blocks[b];
            register_set_free(&block->use);
            register_set_free(&block->def);
            register_set_free(&block->live_in);
            register_set_free(&block->live_out);
            if (block->instructions){
                for (size_t i = 0; i < block->instruction_count; i++){
                    register_set_free(&block->instructions[i].live_before);
                    register_set_free(&block->instructions[i].live_after);
                }
                free(block->instructions);
            }
        }
        free(function->blocks);
    }
}
void mir_liveness_free(MirLiveness *result){
    if (!result)
        return;
    if (result->functions){
        for (size_t i = 0; i < result->function_count; i++)
            function_liveness_free(&result->functions[i]);
        free(result->functions);
    }
    free(result);
}
static MirLivenessStatus append_segment(MirRegisterLiveness *reg, size_t start, size_t end){
    MirLiveSegment *segments = realloc(reg->segments, (reg->segment_count + 1) * sizeof(*segments));
    if (!segments)
        return MIR_LIVENESS_OUT_OF_MEMORY;
    reg->segments = segments;
    reg->segments[reg->segment_count].start = start;
    reg->segments[reg->segment_count].end = end;
    reg->segment_count++;
    return MIR_LIVENESS_OK;
}
static MirLivenessStatus collect_regs(const MirFunction *function, int **ids_out, size_t *count_out){
    int *ids = NULL;
    size_t count = 0;
    size_t capacity = 0;
    MirLivenessStatus status = MIR_LIVENESS_OK;
    for (size_t i = 0; i < function->parameter_count && status == MIR_LIVENESS_OK; i++)
        status = push_id(&ids, &count, &capacity, function->parameters[i].vreg);
    for (size_t b = 0; b < function->block_count && status == MIR_LIVENESS_OK; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count && status == MIR_LIVENESS_OK; i++){
            const MirInstruction *instruction = &block->instructions[i];
            int definition = instruction_definition(instruction);
            if (definition >= 0)
                status = push_id(&ids, &count, &capacity, definition);
            if (instruction->op == MIR_PHI){
                /* Phi arguments are uses on predecessor edges;
                 * collect them here even though the generic use
                 * count below treats phis as use-free in their
                 * own block. */
                for (size_t a = 0; a < instruction->argument_count && status == MIR_LIVENESS_OK; a++)
                    status = push_id(&ids, &count, &capacity, instruction->arguments[a]);
            }
            size_t uses = instruction_use_count(instruction);
            for (size_t u = 0; u < uses && status == MIR_LIVENESS_OK; u++)
                status = push_id(&ids, &count, &capacity, instruction_use_at(instruction, u));
        }
    }
    if (status != MIR_LIVENESS_OK){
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
    return MIR_LIVENESS_OK;
}
static MirLivenessStatus analyze_function(const MirFunction *function, MirFunctionLiveness *out){
    memset(out, 0, sizeof(*out));
    out->function_id = function->id;
    int *ids = NULL;
    size_t reg_count = 0;
    MirLivenessStatus status = collect_regs(function, &ids, &reg_count);
    if (status != MIR_LIVENESS_OK)
        return status;
    size_t block_count = function->block_count;
    size_t words = (reg_count + 63) / 64;
    unsigned char *is_param = NULL;
    unsigned long long *use_bits = NULL;
    unsigned long long *def_bits = NULL;
    unsigned long long *live_in = NULL;
    unsigned long long *live_out = NULL;
    unsigned char *reachable = NULL;
    size_t *stack = NULL;
    unsigned char *in_stack = NULL;
    unsigned long long *scratch_in = NULL;
    unsigned long long *scratch_out = NULL;
    unsigned long long *defined_here = NULL;
    if (reg_count){
        if (reg_count > SIZE_MAX / sizeof(*is_param) || block_count > SIZE_MAX / (words * sizeof(*live_in)))
            status = MIR_LIVENESS_OUT_OF_MEMORY;
        else {
            is_param = calloc(reg_count, sizeof(*is_param));
            use_bits = calloc(block_count, words * sizeof(*use_bits));
            def_bits = calloc(block_count, words * sizeof(*def_bits));
            live_in = calloc(block_count, words * sizeof(*live_in));
            live_out = calloc(block_count, words * sizeof(*live_out));
            defined_here = calloc(words, sizeof(*defined_here));
            scratch_in = calloc(words, sizeof(*scratch_in));
            scratch_out = calloc(words, sizeof(*scratch_out));
            if (!is_param || !use_bits || !def_bits || !live_in || !live_out || !defined_here || !scratch_in || !scratch_out)
                status = MIR_LIVENESS_OUT_OF_MEMORY;
        }
    }
    if (block_count && block_count <= SIZE_MAX / sizeof(*reachable)){
        reachable = calloc(block_count, sizeof(*reachable));
        stack = malloc(block_count * sizeof(*stack));
        in_stack = calloc(block_count, sizeof(*in_stack));
        if (!reachable || !stack || !in_stack)
            status = MIR_LIVENESS_OUT_OF_MEMORY;
    }
    if (status == MIR_LIVENESS_OK && reg_count){
        out->registers = calloc(reg_count, sizeof(*out->registers));
        if (!out->registers)
            status = MIR_LIVENESS_OUT_OF_MEMORY;
        else
            out->register_count = reg_count;
    }
    if (status == MIR_LIVENESS_OK && block_count){
        out->blocks = calloc(block_count, sizeof(*out->blocks));
        if (!out->blocks)
            status = MIR_LIVENESS_OUT_OF_MEMORY;
        else
            out->block_count = block_count;
    }
    for (size_t i = 0; i < out->register_count; i++){
        out->registers[i].vreg = ids[i];
        out->registers[i].first_definition = -1;
        out->registers[i].last_use = -1;
    }
    for (size_t i = 0; i < function->parameter_count && status == MIR_LIVENESS_OK; i++){
        int column = reg_column(ids, reg_count, function->parameters[i].vreg);
        if (column < 0){
            status = MIR_LIVENESS_INVALID_MIR;
            break;
        }
        if (is_param)
            is_param[column] = 1;
        out->registers[column].has_definition = 1;
        out->registers[column].first_definition = -1;
    }
    /* USE (upward-exposed uses) and DEF per block. */
    for (size_t b = 0; b < block_count && status == MIR_LIVENESS_OK; b++){
        const MirBasicBlock *block = &function->blocks[b];
        if (reg_count)
            memset(defined_here, 0, words * sizeof(*defined_here));
        for (size_t i = 0; i < block->instruction_count && status == MIR_LIVENESS_OK; i++){
            const MirInstruction *instruction = &block->instructions[i];
            size_t uses = instruction_use_count(instruction);
            for (size_t u = 0; u < uses; u++){
                int column = reg_column(ids, reg_count, instruction_use_at(instruction, u));
                if (column < 0)
                    continue;
                if (reg_count && !bit_test(defined_here, (size_t)column))
                    bit_set(&use_bits[b * words], (size_t)column);
            }
            int definition = instruction_definition(instruction);
            if (definition >= 0){
                int column = reg_column(ids, reg_count, definition);
                if (column >= 0 && reg_count){
                    bit_set(&def_bits[b * words], (size_t)column);
                    bit_set(defined_here, (size_t)column);
                }
            }
        }
    }
    /* Reachability from the entry block over explicit successors. */
    if (block_count && status == MIR_LIVENESS_OK){
        size_t depth = 0;
        stack[depth++] = 0;
        reachable[0] = 1;
        while (depth){
            size_t current = stack[--depth];
            const MirBasicBlock *block = &function->blocks[current];
            for (size_t s = 0; s < block->successor_count; s++){
                int target = block->successor_ids[s];
                if (target < 0 || (size_t)target >= block_count){
                    status = MIR_LIVENESS_INVALID_MIR;
                    break;
                }
                if (!reachable[target]){
                    reachable[target] = 1;
                    stack[depth++] = (size_t)target;
                }
            }
            if (status != MIR_LIVENESS_OK)
                break;
        }
    }
    /* Backward worklist fixed point over reachable blocks. */
    if (reg_count && status == MIR_LIVENESS_OK){
        size_t depth = 0;
        for (size_t b = 0; b < block_count; b++){
            if (reachable[b]){
                stack[depth++] = b;
                in_stack[b] = 1;
            }
        }
        while (depth && status == MIR_LIVENESS_OK){
            size_t b = stack[--depth];
            in_stack[b] = 0;
            const MirBasicBlock *block = &function->blocks[b];
            memset(scratch_out, 0, words * sizeof(*scratch_out));
            for (size_t s = 0; s < block->successor_count; s++){
                int target = block->successor_ids[s];
                if (target < 0 || (size_t)target >= block_count || !reachable[target])
                    continue;
                for (size_t w = 0; w < words; w++)
                    scratch_out[w] |= live_in[(size_t)target * words + w];
                /* Phi arguments of the successor are used at the
                 * end of this predecessor block. */
                const MirBasicBlock *target_block = &function->blocks[target];
                size_t pred_index = 0;
                int found_pred = 0;
                for (size_t pi = 0; pi < target_block->predecessor_count; pi++){
                    if (target_block->predecessor_ids[pi] == block->id){
                        pred_index = pi;
                        found_pred = 1;
                    }
                }
                if (found_pred){
                    for (size_t i = 0; i < target_block->instruction_count; i++){
                        const MirInstruction *phi = &target_block->instructions[i];
                        if (phi->op != MIR_PHI)
                            break;
                        if (pred_index >= phi->argument_count)
                            continue;
                        int column = reg_column(ids, reg_count, phi->arguments[pred_index]);
                        if (column >= 0)
                            bit_set(scratch_out, (size_t)column);
                    }
                }
            }
            memcpy(scratch_in, &use_bits[b * words], words * sizeof(*scratch_in));
            for (size_t w = 0; w < words; w++)
                scratch_in[w] |= scratch_out[w] & ~def_bits[b * words + w];
            if (memcmp(scratch_in, &live_in[b * words], words * sizeof(*scratch_in)) != 0 ||
                memcmp(scratch_out, &live_out[b * words], words * sizeof(*scratch_out)) != 0){
                memcpy(&live_in[b * words], scratch_in, words * sizeof(*scratch_in));
                memcpy(&live_out[b * words], scratch_out, words * sizeof(*scratch_out));
                for (size_t p = 0; p < block->predecessor_count; p++){
                    int pred = block->predecessor_ids[p];
                    if (pred < 0 || (size_t)pred >= block_count || !reachable[pred] || in_stack[pred])
                        continue;
                    stack[depth++] = (size_t)pred;
                    in_stack[pred] = 1;
                }
            }
        }
    }
    /* First definitions and last uses over all blocks. */
    for (size_t b = 0; b < block_count && status == MIR_LIVENESS_OK; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirInstruction *instruction = &block->instructions[i];
            size_t position = block->start_index + i;
            int definition = instruction_definition(instruction);
            if (definition >= 0){
                int column = reg_column(ids, reg_count, definition);
                if (column >= 0){
                    MirRegisterLiveness *reg = &out->registers[column];
                    if (!reg->has_definition){
                        reg->has_definition = 1;
                        reg->first_definition = (int64_t)position;
                    }
                }
            }
            size_t uses = instruction_use_count(instruction);
            for (size_t u = 0; u < uses && status == MIR_LIVENESS_OK; u++){
                int column = reg_column(ids, reg_count, instruction_use_at(instruction, u));
                if (column >= 0){
                    MirRegisterLiveness *reg = &out->registers[column];
                    reg->has_use = 1;
                    reg->last_use = (int64_t)position;
                }
            }
            if (instruction->op == MIR_PHI){
                for (size_t a = 0; a < instruction->argument_count; a++){
                    int column = reg_column(ids, reg_count, instruction->arguments[a]);
                    if (column < 0)
                        continue;
                    int64_t use_position = (int64_t)position;
                    int pred = a < block->predecessor_count ? block->predecessor_ids[a] : -1;
                    if (pred >= 0 && (size_t)pred < block_count && function->blocks[pred].end_index)
                        use_position = (int64_t)(function->blocks[pred].end_index - 1);
                    MirRegisterLiveness *reg = &out->registers[column];
                    reg->has_use = 1;
                    if (use_position > reg->last_use)
                        reg->last_use = use_position;
                }
            }
        }
    }
    /* Block sets and instruction-level sets, plus live segments. */
    for (size_t b = 0; b < block_count && status == MIR_LIVENESS_OK; b++){
        const MirBasicBlock *block = &function->blocks[b];
        MirBlockLiveness *block_out = &out->blocks[b];
        block_out->block_id = block->id;
        block_out->instruction_count = block->instruction_count;
        if (block->instruction_count){
            if (block->instruction_count > SIZE_MAX / sizeof(*block_out->instructions)){
                status = MIR_LIVENESS_OUT_OF_MEMORY;
                break;
            }
            block_out->instructions = calloc(block->instruction_count, sizeof(*block_out->instructions));
            if (!block_out->instructions){
                status = MIR_LIVENESS_OUT_OF_MEMORY;
                break;
            }
        }
        if (reg_count){
            status = set_from_bits(&use_bits[b * words], ids, reg_count, &block_out->use);
            if (status == MIR_LIVENESS_OK)
                status = set_from_bits(&def_bits[b * words], ids, reg_count, &block_out->def);
            if (status == MIR_LIVENESS_OK && reachable[b]){
                status = set_from_bits(&live_in[b * words], ids, reg_count, &block_out->live_in);
                if (status == MIR_LIVENESS_OK)
                    status = set_from_bits(&live_out[b * words], ids, reg_count, &block_out->live_out);
            }
        }
        if (status != MIR_LIVENESS_OK || !reg_count || !reachable[b])
            continue;
        size_t count = block->instruction_count;
        unsigned long long *before_bits = NULL;
        unsigned long long *after_bits = NULL;
        unsigned long long *current = NULL;
        if (count > SIZE_MAX / (words * sizeof(*before_bits))){
            status = MIR_LIVENESS_OUT_OF_MEMORY;
            break;
        }
        before_bits = calloc(count * words, sizeof(*before_bits));
        after_bits = calloc(count * words, sizeof(*after_bits));
        current = malloc(words * sizeof(*current));
        if (!before_bits || !after_bits || !current){
            free(before_bits);
            free(after_bits);
            free(current);
            status = MIR_LIVENESS_OUT_OF_MEMORY;
            break;
        }
        memcpy(current, &live_out[b * words], words * sizeof(*current));
        for (size_t rev = 0; rev < count; rev++){
            size_t i = count - 1 - rev;
            const MirInstruction *instruction = &block->instructions[i];
            unsigned long long *before = &before_bits[i * words];
            unsigned long long *after = &after_bits[i * words];
            memcpy(after, current, words * sizeof(*after));
            memcpy(before, current, words * sizeof(*before));
            int definition = instruction_definition(instruction);
            if (definition >= 0){
                int column = reg_column(ids, reg_count, definition);
                if (column >= 0)
                    before[column / 64] &= ~(1ULL << (column % 64));
            }
            size_t uses = instruction_use_count(instruction);
            for (size_t u = 0; u < uses; u++){
                int column = reg_column(ids, reg_count, instruction_use_at(instruction, u));
                if (column >= 0)
                    bit_set(before, (size_t)column);
            }
            memcpy(current, before, words * sizeof(*current));
        }
        for (size_t i = 0; i < count && status == MIR_LIVENESS_OK; i++){
            status = set_from_bits(&before_bits[i * words], ids, reg_count, &block_out->instructions[i].live_before);
            if (status == MIR_LIVENESS_OK)
                status = set_from_bits(&after_bits[i * words], ids, reg_count, &block_out->instructions[i].live_after);
        }
        {
            /* Segment building by touched-column tracking instead
             * of scanning every register at every instruction. */
            static const int debruijn[64] = {
                0, 1, 59, 2, 60, 40, 54, 3, 61, 32, 49, 41, 55, 19, 35, 4,
                62, 52, 30, 33, 50, 12, 14, 42, 56, 16, 27, 20, 36, 23, 44, 5,
                63, 58, 39, 53, 31, 48, 18, 34, 51, 29, 11, 13, 15, 26, 22, 43,
                57, 38, 47, 17, 28, 10, 25, 21, 37, 46, 9, 24, 45, 8, 7, 6
            };
            size_t *run_start = malloc(reg_count * sizeof(*run_start));
            int *last_seen = malloc(reg_count * sizeof(*last_seen));
            int *active_list = malloc(reg_count * sizeof(*active_list));
            unsigned char *is_active = calloc(reg_count, sizeof(*is_active));
            if (!run_start || !last_seen || !active_list || !is_active){
                free(run_start);
                free(last_seen);
                free(active_list);
                free(is_active);
                free(before_bits);
                free(after_bits);
                free(current);
                return MIR_LIVENESS_OUT_OF_MEMORY;
            }
            for (size_t c = 0; c < reg_count; c++)
                last_seen[c] = -1;
            size_t active_count = 0;
            for (size_t i = 0; i < count && status == MIR_LIVENESS_OK; i++){
                size_t position = block->start_index + i;
                for (size_t w = 0; w < words; w++){
                    unsigned long long word = before_bits[i * words + w] | after_bits[i * words + w];
                    while (word){
                        unsigned long long low = word & (~word + 1ULL);
                        int bit = debruijn[(low * 0x03F566ED27179461ULL) >> 58];
                        word ^= low;
                        size_t column = w * 64 + (size_t)bit;
                        if (column >= reg_count)
                            continue;
                        last_seen[column] = (int)i;
                        if (!is_active[column]){
                            is_active[column] = 1;
                            run_start[column] = position;
                            active_list[active_count++] = (int)column;
                        }
                    }
                }
                size_t kept = 0;
                for (size_t r = 0; r < active_count; r++){
                    int column = active_list[r];
                    if (last_seen[column] == (int)i){
                        active_list[kept++] = column;
                    } else {
                        status = append_segment(&out->registers[column], run_start[column], position);
                        is_active[column] = 0;
                        if (status != MIR_LIVENESS_OK)
                            break;
                    }
                }
                active_count = kept;
            }
            for (size_t r = 0; r < active_count && status == MIR_LIVENESS_OK; r++){
                int column = active_list[r];
                status = append_segment(&out->registers[column], run_start[column], block->start_index + count);
            }
            free(run_start);
            free(last_seen);
            free(active_list);
            free(is_active);
            if (status != MIR_LIVENESS_OK){
                free(before_bits);
                free(after_bits);
                free(current);
                return status;
            }
        }
        free(before_bits);
        free(after_bits);
        free(current);
    }
    /* Parameters are defined at entry, before the first instruction. */
    if (status == MIR_LIVENESS_OK && block_count){
        size_t entry_start = function->blocks[0].start_index;
        size_t entry_end = function->blocks[0].end_index;
        for (size_t column = 0; column < reg_count; column++){
            if (!is_param || !is_param[column])
                continue;
            for (size_t s = 0; s < out->registers[column].segment_count; s++){
                MirLiveSegment *segment = &out->registers[column].segments[s];
                if (segment->start >= entry_start && segment->start < entry_end && segment->start > entry_start)
                    segment->start = entry_start;
            }
        }
    }
    free(is_param);
    free(use_bits);
    free(def_bits);
    free(live_in);
    free(live_out);
    free(reachable);
    free(stack);
    free(in_stack);
    free(scratch_in);
    free(scratch_out);
    free(defined_here);
    free(ids);
    return status;
}
MirLivenessStatus mir_liveness_analyze(const MirModule *module, MirLiveness **out_result){
    if (out_result)
        *out_result = NULL;
    if (!module || !out_result)
        return MIR_LIVENESS_INVALID_MODULE;
    MirValidateStatus validated = mir_validate(module);
    if (validated == MIR_VALID_OUT_OF_MEMORY)
        return MIR_LIVENESS_OUT_OF_MEMORY;
    if (validated != MIR_VALID_OK)
        return MIR_LIVENESS_INVALID_MIR;
    MirLiveness *result = calloc(1, sizeof(*result));
    if (!result)
        return MIR_LIVENESS_OUT_OF_MEMORY;
    if (module->function_count){
        result->functions = calloc(module->function_count, sizeof(*result->functions));
        if (!result->functions){
            free(result);
            return MIR_LIVENESS_OUT_OF_MEMORY;
        }
        result->function_count = module->function_count;
    }
    for (size_t i = 0; i < module->function_count; i++){
        MirLivenessStatus status = analyze_function(&module->functions[i], &result->functions[i]);
        if (status != MIR_LIVENESS_OK){
            mir_liveness_free(result);
            return status;
        }
    }
    *out_result = result;
    return MIR_LIVENESS_OK;
}
const char *mir_liveness_status_string(MirLivenessStatus status){
    switch (status){
    case MIR_LIVENESS_OK: return "ok";
    case MIR_LIVENESS_INVALID_MODULE: return "invalid module";
    case MIR_LIVENESS_INVALID_MIR: return "invalid MIR";
    case MIR_LIVENESS_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
