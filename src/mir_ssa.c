/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "mir_ssa.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
/*
 * SSA construction (stage 1): dominators, dominance
 * frontiers, phi placement and renaming for eligible slots.
 * See include/mir_ssa.h for the scope of this stage.
 */
typedef struct {
    size_t block;
    size_t slot;
    int dest;
} PhiInfo;
typedef struct {
    int *values;
    size_t count;
    size_t capacity;
} VregStack;
typedef struct {
    MirFunction *function;
    size_t slot_count;
    unsigned char *eligible;
    VregStack *stacks;
    int *idom;
    unsigned char *reachable;
    unsigned char *dominates;
    unsigned char *dominance_frontier;
    PhiInfo *phis;
    size_t phi_count;
    size_t phi_capacity;
    int next_vreg;
    MirSsaStatus status;
} SsaFunction;
static int block_index_of(const MirFunction *function, int block_id){
    for (size_t b = 0; b < function->block_count; b++){
        if (function->blocks[b].id == block_id)
            return (int)b;
    }
    return -1;
}
static int slot_index_of(const MirFunction *function, int slot_id){
    for (size_t s = 0; s < function->slot_count; s++){
        if (function->slots[s].slot_id == slot_id)
            return (int)s;
    }
    return -1;
}
static int stack_push(VregStack *stack, int vreg){
    if (stack->count == stack->capacity){
        size_t next = stack->capacity ? stack->capacity * 2 : 8;
        int *grown = realloc(stack->values, next * sizeof(*grown));
        if (!grown)
            return 0;
        stack->values = grown;
        stack->capacity = next;
    }
    stack->values[stack->count++] = vreg;
    return 1;
}
static int stack_top(const VregStack *stack){
    return stack->count ? stack->values[stack->count - 1] : -1;
}
static void compute_reachable(SsaFunction *ctx){
    const MirFunction *function = ctx->function;
    size_t *stack = malloc((function->block_count ? function->block_count : 1) * sizeof(*stack));
    if (!stack){
        ctx->status = MIR_SSA_OUT_OF_MEMORY;
        return;
    }
    size_t depth = 0;
    ctx->reachable[0] = 1;
    stack[depth++] = 0;
    while (depth){
        size_t current = stack[--depth];
        const MirBasicBlock *block = &function->blocks[current];
        for (size_t s = 0; s < block->successor_count; s++){
            int target = block_index_of(function, block->successor_ids[s]);
            if (target >= 0 && !ctx->reachable[target]){
                ctx->reachable[target] = 1;
                stack[depth++] = (size_t)target;
            }
        }
    }
    free(stack);
}
static MirSsaStatus compute_dominators(SsaFunction *ctx){
    const MirFunction *function = ctx->function;
    size_t n = function->block_count;
    ctx->dominates = calloc(n * n, sizeof(*ctx->dominates));
    ctx->dominance_frontier = calloc(n * n, sizeof(*ctx->dominance_frontier));
    ctx->idom = malloc(n * sizeof(*ctx->idom));
    if (!ctx->dominates || !ctx->dominance_frontier || !ctx->idom)
        return MIR_SSA_OUT_OF_MEMORY;
    for (size_t b = 0; b < n; b++){
        ctx->idom[b] = -1;
        for (size_t d = 0; d < n; d++)
            ctx->dominates[b * n + d] = ctx->reachable[b] && ctx->reachable[d];
        ctx->dominates[b * n + b] = ctx->reachable[b];
    }
    for (size_t d = 0; d < n; d++)
        ctx->dominates[d] = d == 0 && ctx->reachable[0];
    int changed = 1;
    unsigned char *next_set = malloc(n);
    if (!next_set)
        return MIR_SSA_OUT_OF_MEMORY;
    while (changed){
        changed = 0;
        for (size_t b = 1; b < n; b++){
            if (!ctx->reachable[b])
                continue;
            int seen_pred = 0;
            for (size_t d = 0; d < n; d++)
                next_set[d] = 1;
            const MirBasicBlock *block = &function->blocks[b];
            for (size_t pi = 0; pi < block->predecessor_count; pi++){
                int pred = block_index_of(function, block->predecessor_ids[pi]);
                if (pred < 0 || !ctx->reachable[pred])
                    continue;
                seen_pred = 1;
                for (size_t d = 0; d < n; d++)
                    next_set[d] = next_set[d] && ctx->dominates[(size_t)pred * n + d];
            }
            if (!seen_pred)
                continue;
            next_set[b] = 1;
            if (memcmp(next_set, &ctx->dominates[b * n], n) != 0){
                memcpy(&ctx->dominates[b * n], next_set, n);
                changed = 1;
            }
        }
    }
    free(next_set);
    ctx->idom[0] = 0;
    for (size_t b = 1; b < n; b++){
        if (!ctx->reachable[b])
            continue;
        int best = -1;
        size_t best_size = 0;
        for (size_t d = 0; d < n; d++){
            if (d == b || !ctx->dominates[b * n + d])
                continue;
            size_t size = 0;
            for (size_t e = 0; e < n; e++)
                size += ctx->dominates[d * n + e];
            if (best < 0 || size > best_size){
                best = (int)d;
                best_size = size;
            }
        }
        ctx->idom[b] = best;
    }
    for (size_t y = 0; y < n; y++){
        if (!ctx->reachable[y])
            continue;
        const MirBasicBlock *block = &function->blocks[y];
        for (size_t pi = 0; pi < block->predecessor_count; pi++){
            int pred = block_index_of(function, block->predecessor_ids[pi]);
            if (pred < 0 || !ctx->reachable[pred])
                continue;
            for (size_t x = 0; x < n; x++){
                if (!ctx->dominates[(size_t)pred * n + x])
                    continue;
                if (x == y || !ctx->dominates[y * n + x])
                    ctx->dominance_frontier[x * n + y] = 1;
            }
        }
    }
    return MIR_SSA_OK;
}
static int slot_is_captured(const MirModule *module, const MirFunction *function, size_t slot_index){
    int slot_id = function->slots[slot_index].slot_id;
    for (size_t c = 0; c < function->capture_count; c++){
        if (function->captures[c].slot_id == slot_id)
            return 1;
    }
    for (size_t f = 0; f < module->function_count; f++){
        const MirFunction *other = &module->functions[f];
        for (size_t c = 0; c < other->capture_count; c++){
            if (other->captures[c].function_id == function->id &&
                other->captures[c].variable_id == function->slots[slot_index].variable_id)
                return 1;
        }
    }
    return 0;
}
static int slot_has_param(const MirFunction *function, size_t slot_index){
    for (size_t p = 0; p < function->parameter_count; p++){
        if (function->parameters[p].variable_id == function->slots[slot_index].variable_id)
            return 1;
    }
    return 0;
}
static int slot_must_defined(SsaFunction *ctx, size_t slot_index){
    const MirFunction *function = ctx->function;
    size_t n = function->block_count;
    int slot_id = function->slots[slot_index].slot_id;
    int *in_def = malloc(n * sizeof(*in_def));
    if (!in_def){
        ctx->status = MIR_SSA_OUT_OF_MEMORY;
        return 0;
    }
    for (size_t b = 0; b < n; b++)
        in_def[b] = b == 0 ? slot_has_param(function, slot_index) : 1;
    int changed = 1;
    while (changed){
        changed = 0;
        for (size_t b = 1; b < n; b++){
            if (!ctx->reachable[b])
                continue;
            int next = 1;
            int seen_pred = 0;
            const MirBasicBlock *block = &function->blocks[b];
            for (size_t pi = 0; pi < block->predecessor_count; pi++){
                int pred = block_index_of(function, block->predecessor_ids[pi]);
                if (pred < 0 || !ctx->reachable[pred])
                    continue;
                seen_pred = 1;
                int pred_out = in_def[pred];
                const MirBasicBlock *pred_block = &function->blocks[pred];
                for (size_t i = 0; i < pred_block->instruction_count && !pred_out; i++){
                    const MirInstruction *instruction = &pred_block->instructions[i];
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
    for (size_t b = 0; b < n && eligible; b++){
        if (!ctx->reachable[b])
            continue;
        int defined = in_def[b];
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirInstruction *instruction = &block->instructions[i];
            if (instruction->slot_id != slot_id)
                continue;
            if (instruction->op == MIR_STORE)
                defined = 1;
            else if (instruction->op == MIR_LOAD && !defined)
                eligible = 0;
        }
    }
    free(in_def);
    return eligible;
}
static int compute_eligibility(const MirModule *module, SsaFunction *ctx){
    const MirFunction *function = ctx->function;
    /* Unreachable blocks keep their memory operations; they
     * never execute, and phi arguments for unreachable
     * predecessors are filled with a placeholder after pruning. */
    for (size_t sl = 0; sl < function->slot_count; sl++){
        int slot_id = function->slots[sl].slot_id;
        if (function->slots[sl].array_length || slot_is_captured(module, function, sl))
            continue;
        int address_taken = 0;
        for (size_t b = 0; b < function->block_count && !address_taken; b++){
            const MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                const MirInstruction *instruction = &block->instructions[i];
                if (instruction->op == MIR_ADDR && instruction->slot_id == slot_id)
                    address_taken = 1;
            }
        }
        if (address_taken)
            continue;
        if (slot_must_defined(ctx, sl))
            ctx->eligible[sl] = 1;
        if (ctx->status != MIR_SSA_OK)
            return 0;
    }
    return 1;
}
static MirSsaStatus append_phi_info(SsaFunction *ctx, size_t block, size_t slot, int dest){
    if (ctx->phi_count == ctx->phi_capacity){
        size_t next = ctx->phi_capacity ? ctx->phi_capacity * 2 : 16;
        PhiInfo *grown = realloc(ctx->phis, next * sizeof(*grown));
        if (!grown)
            return MIR_SSA_OUT_OF_MEMORY;
        ctx->phis = grown;
        ctx->phi_capacity = next;
    }
    ctx->phis[ctx->phi_count].block = block;
    ctx->phis[ctx->phi_count].slot = slot;
    ctx->phis[ctx->phi_count].dest = dest;
    ctx->phi_count++;
    return MIR_SSA_OK;
}
static MirSsaStatus insert_phi(SsaFunction *ctx, size_t block_index, int dest, MirValueKind kind){
    MirFunction *function = ctx->function;
    MirBasicBlock *block = &function->blocks[block_index];
    size_t pred_count = block->predecessor_count;
    int *arguments = malloc((pred_count ? pred_count : 1) * sizeof(*arguments));
    if (!arguments)
        return MIR_SSA_OUT_OF_MEMORY;
    for (size_t i = 0; i < pred_count; i++)
        arguments[i] = -1;
    size_t position = 0;
    while (position < block->instruction_count && block->instructions[position].op == MIR_PHI)
        position++;
    size_t line = position < block->instruction_count ? block->instructions[position].line : 1;
    MirInstruction *grown = realloc(block->instructions,
        (block->instruction_count + 1) * sizeof(*grown));
    if (!grown){
        free(arguments);
        return MIR_SSA_OUT_OF_MEMORY;
    }
    block->instructions = grown;
    memmove(&block->instructions[position + 1], &block->instructions[position],
            (block->instruction_count - position) * sizeof(*block->instructions));
    memset(&block->instructions[position], 0, sizeof(block->instructions[position]));
    MirInstruction *phi = &block->instructions[position];
    phi->op = MIR_PHI;
    phi->destination = dest;
    phi->source1 = -1;
    phi->source2 = -1;
    phi->slot_id = -1;
    phi->label_id = -1;
    phi->function_id = -1;
    phi->kind = kind;
    phi->arguments = arguments;
    phi->argument_count = pred_count;
    phi->line = line;
    block->instruction_count++;
    return MIR_SSA_OK;
}
static MirSsaStatus place_phis(SsaFunction *ctx, size_t slot_index){
    const MirFunction *function = ctx->function;
    size_t n = function->block_count;
    int slot_id = function->slots[slot_index].slot_id;
    unsigned char *has_phi = calloc(n, sizeof(*has_phi));
    unsigned char *enqueued = calloc(n, sizeof(*enqueued));
    size_t *queue = malloc(n * sizeof(*queue));
    if (!has_phi || !enqueued || !queue){
        free(has_phi);
        free(enqueued);
        free(queue);
        return MIR_SSA_OUT_OF_MEMORY;
    }
    size_t queue_head = 0;
    size_t queue_tail = 0;
    if (slot_has_param(function, slot_index) && n){
        enqueued[0] = 1;
        queue[queue_tail++] = 0;
    }
    for (size_t b = 0; b < n; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirInstruction *instruction = &block->instructions[i];
            if (instruction->slot_id == slot_id && instruction->op == MIR_STORE){
                if (!enqueued[b]){
                    enqueued[b] = 1;
                    queue[queue_tail++] = b;
                }
                break;
            }
        }
    }
    MirSsaStatus status = MIR_SSA_OK;
    while (queue_head < queue_tail && status == MIR_SSA_OK){
        size_t x = queue[queue_head++];
        for (size_t y = 0; y < n; y++){
            if (!ctx->dominance_frontier[x * n + y] || has_phi[y] || y == 0)
                continue;
            has_phi[y] = 1;
            if (ctx->next_vreg == INT_MAX){
                status = MIR_SSA_OUT_OF_MEMORY;
                break;
            }
            int dest = ++ctx->next_vreg;
            status = append_phi_info(ctx, y, slot_index, dest);
            if (status == MIR_SSA_OK)
                status = insert_phi(ctx, y, dest, function->slots[slot_index].kind);
            if (!enqueued[y]){
                enqueued[y] = 1;
                queue[queue_tail++] = y;
            }
        }
    }
    free(has_phi);
    free(enqueued);
    free(queue);
    return status;
}
static int phi_slot_for_dest(const SsaFunction *ctx, int dest){
    for (size_t i = 0; i < ctx->phi_count; i++){
        if (ctx->phis[i].dest == dest)
            return (int)ctx->phis[i].slot;
    }
    return -1;
}
static MirInstruction *find_phi_instruction(MirFunction *function, size_t block_index, int dest){
    MirBasicBlock *block = &function->blocks[block_index];
    for (size_t i = 0; i < block->instruction_count; i++){
        if (block->instructions[i].op == MIR_PHI && block->instructions[i].destination == dest)
            return &block->instructions[i];
    }
    return NULL;
}
static void rename_block(SsaFunction *ctx, size_t block_index){
    if (ctx->status != MIR_SSA_OK)
        return;
    MirFunction *function = ctx->function;
    size_t n = function->block_count;
    size_t *saved = malloc((ctx->slot_count ? ctx->slot_count : 1) * sizeof(*saved));
    if (!saved){
        ctx->status = MIR_SSA_OUT_OF_MEMORY;
        return;
    }
    for (size_t sl = 0; sl < ctx->slot_count; sl++)
        saved[sl] = ctx->stacks[sl].count;
    MirBasicBlock *block = &function->blocks[block_index];
    for (size_t i = 0; i < block->instruction_count && block->instructions[i].op == MIR_PHI; i++){
        int dest = block->instructions[i].destination;
        int sl = phi_slot_for_dest(ctx, dest);
        if (sl >= 0 && !stack_push(&ctx->stacks[sl], dest)){
            ctx->status = MIR_SSA_OUT_OF_MEMORY;
            free(saved);
            return;
        }
    }
    for (size_t i = 0; i < block->instruction_count && ctx->status == MIR_SSA_OK; i++){
        MirInstruction *instruction = &block->instructions[i];
        if (instruction->op != MIR_LOAD && instruction->op != MIR_STORE)
            continue;
        int sl = slot_index_of(function, instruction->slot_id);
        if (sl < 0 || !ctx->eligible[sl])
            continue;
        if (instruction->op == MIR_LOAD){
            int top = stack_top(&ctx->stacks[sl]);
            if (top < 0){
                ctx->status = MIR_SSA_NOT_SSA;
                break;
            }
            instruction->op = MIR_MOV;
            instruction->source1 = top;
        } else {
            if (ctx->next_vreg == INT_MAX){
                ctx->status = MIR_SSA_OUT_OF_MEMORY;
                break;
            }
            int fresh = ++ctx->next_vreg;
            instruction->op = MIR_MOV;
            instruction->destination = fresh;
            if (!stack_push(&ctx->stacks[sl], fresh)){
                ctx->status = MIR_SSA_OUT_OF_MEMORY;
                break;
            }
        }
        instruction->slot_id = -1;
        free(instruction->name);
        instruction->name = NULL;
    }
    if (ctx->status == MIR_SSA_OK){
        for (size_t s = 0; s < block->successor_count && ctx->status == MIR_SSA_OK; s++){
            int succ = block_index_of(function, block->successor_ids[s]);
            if (succ < 0)
                continue;
            size_t pred_index = 0;
            int found = 0;
            const MirBasicBlock *succ_block = &function->blocks[succ];
            for (size_t pi = 0; pi < succ_block->predecessor_count; pi++){
                if (succ_block->predecessor_ids[pi] == function->blocks[block_index].id){
                    pred_index = pi;
                    found = 1;
                }
            }
            if (!found)
                continue;
            for (size_t ph = 0; ph < ctx->phi_count; ph++){
                if (ctx->phis[ph].block != (size_t)succ)
                    continue;
                int top = stack_top(&ctx->stacks[ctx->phis[ph].slot]);
                MirInstruction *phi = find_phi_instruction(function, (size_t)succ, ctx->phis[ph].dest);
                if (!phi){
                    ctx->status = MIR_SSA_NOT_SSA;
                    break;
                }
                /* No reaching definition on this predecessor path:
                 * the phi is dead (a live use would contradict
                 * must-definedness) and is pruned after renaming.
                 * Leave the argument unfilled for now. */
                if (top >= 0)
                    phi->arguments[pred_index] = top;
            }
        }
    }
    for (size_t child = 0; child < n && ctx->status == MIR_SSA_OK; child++){
        if (child != block_index && ctx->reachable[child] && ctx->idom[child] == (int)block_index)
            rename_block(ctx, child);
    }
    for (size_t sl = 0; sl < ctx->slot_count; sl++)
        ctx->stacks[sl].count = saved[sl];
    free(saved);
}
static int instruction_uses_vreg(const MirInstruction *instruction, int vreg){
    if (instruction->source1 == vreg || instruction->source2 == vreg)
        return 1;
    for (size_t a = 0; a < instruction->argument_count; a++){
        if (instruction->arguments && instruction->arguments[a] == vreg)
            return 1;
    }
    return 0;
}
static MirSsaStatus prune_dead_phis(SsaFunction *ctx){
    MirFunction *function = ctx->function;
    if (!ctx->phi_count)
        return MIR_SSA_OK;
    unsigned char *alive = calloc(ctx->phi_count, sizeof(*alive));
    if (!alive)
        return MIR_SSA_OUT_OF_MEMORY;
    int changed = 1;
    while (changed){
        changed = 0;
        for (size_t ph = 0; ph < ctx->phi_count; ph++){
            if (alive[ph])
                continue;
            int dest = ctx->phis[ph].dest;
            int used = 0;
            for (size_t b = 0; b < function->block_count && !used; b++){
                const MirBasicBlock *block = &function->blocks[b];
                for (size_t i = 0; i < block->instruction_count && !used; i++){
                    const MirInstruction *instruction = &block->instructions[i];
                    if (instruction->op == MIR_PHI){
                        int user_alive = 0;
                        for (size_t up = 0; up < ctx->phi_count; up++){
                            if (ctx->phis[up].dest == instruction->destination)
                                user_alive = alive[up];
                        }
                        if (!user_alive)
                            continue;
                    }
                    if (instruction_uses_vreg(instruction, dest))
                        used = 1;
                }
            }
            if (used){
                alive[ph] = 1;
                changed = 1;
            }
        }
    }
    for (size_t b = 0; b < function->block_count; b++){
        MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count;){
            MirInstruction *instruction = &block->instructions[i];
            if (instruction->op != MIR_PHI){
                i++;
                continue;
            }
            size_t ph = 0;
            int found = 0;
            for (size_t p = 0; p < ctx->phi_count; p++){
                if (ctx->phis[p].dest == instruction->destination){
                    ph = p;
                    found = 1;
                }
            }
            if (!found || alive[ph]){
                i++;
                continue;
            }
            free(instruction->arguments);
            memmove(&block->instructions[i], &block->instructions[i + 1],
                    (block->instruction_count - i - 1) * sizeof(*block->instructions));
            block->instruction_count--;
        }
    }
    free(alive);
    for (size_t b = 0; b < function->block_count; b++){
        MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            MirInstruction *instruction = &block->instructions[i];
            if (instruction->op != MIR_PHI)
                continue;
            if (!instruction->arguments)
                return MIR_SSA_NOT_SSA;
            for (size_t a = 0; a < instruction->argument_count; a++){
                if (instruction->arguments[a] >= 0)
                    continue;
                int pred = a < block->predecessor_count
                    ? block_index_of(function, block->predecessor_ids[a]) : -1;
                if (pred >= 0 && ctx->reachable[pred])
                    return MIR_SSA_NOT_SSA;
                /* Unreachable predecessor edge: placeholder arg. */
                instruction->arguments[a] = instruction->destination;
            }
        }
    }
    return MIR_SSA_OK;
}
static int compute_max_vreg(const MirFunction *function);
/* Indexed def/use counts (size max_vreg+1). The former per-query
 * rescans of every instruction made copy propagation, DCE and
 * constant folding O(instructions^2) on large blocks. Counts are
 * built once; destination sets never change during the passes that
 * use def_counts, and use_counts are maintained incrementally
 * during dead-instruction sweeps (see decrement_use_counts). */
static MirSsaStatus build_def_counts(const MirFunction *function, int max_vreg, size_t **counts_out, long long **first_pos_out){
    *counts_out = NULL;
    if (first_pos_out)
        *first_pos_out = NULL;
    if (max_vreg < 0)
        return MIR_SSA_OK;
    size_t *counts = calloc((size_t)max_vreg + 1, sizeof(*counts));
    long long *first_pos = NULL;
    if (first_pos_out){
        first_pos = malloc(((size_t)max_vreg + 1) * sizeof(*first_pos));
        if (first_pos){
            for (int i = 0; i <= max_vreg; i++)
                first_pos[i] = -1;
        }
    }
    if (!counts || (first_pos_out && !first_pos)){
        free(counts);
        free(first_pos);
        return MIR_SSA_OUT_OF_MEMORY;
    }
    for (size_t b = 0; b < function->block_count; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            int dest = block->instructions[i].destination;
            if (dest < 0 || dest > max_vreg)
                continue;
            counts[dest]++;
            if (first_pos && first_pos[dest] < 0)
                first_pos[dest] = (long long)(block->start_index + i);
        }
    }
    *counts_out = counts;
    if (first_pos_out)
        *first_pos_out = first_pos;
    return MIR_SSA_OK;
}
static MirSsaStatus build_use_counts(const MirFunction *function, int max_vreg, size_t **counts_out){
    *counts_out = NULL;
    if (max_vreg < 0)
        return MIR_SSA_OK;
    size_t *counts = calloc((size_t)max_vreg + 1, sizeof(*counts));
    if (!counts)
        return MIR_SSA_OUT_OF_MEMORY;
    for (size_t b = 0; b < function->block_count; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirInstruction *instruction = &block->instructions[i];
            if (instruction->source1 >= 0 && instruction->source1 <= max_vreg)
                counts[instruction->source1]++;
            if (instruction->source2 >= 0 && instruction->source2 <= max_vreg)
                counts[instruction->source2]++;
            for (size_t a = 0; a < instruction->argument_count; a++){
                if (instruction->arguments && instruction->arguments[a] >= 0 && instruction->arguments[a] <= max_vreg)
                    counts[instruction->arguments[a]]++;
            }
        }
    }
    *counts_out = counts;
    return MIR_SSA_OK;
}
static void decrement_use_counts(const MirInstruction *instruction, size_t *counts, int max_vreg){
    if (!counts)
        return;
    if (instruction->source1 >= 0 && instruction->source1 <= max_vreg)
        counts[instruction->source1]--;
    if (instruction->source2 >= 0 && instruction->source2 <= max_vreg)
        counts[instruction->source2]--;
    for (size_t a = 0; a < instruction->argument_count; a++){
        if (instruction->arguments && instruction->arguments[a] >= 0 && instruction->arguments[a] <= max_vreg)
            counts[instruction->arguments[a]]--;
    }
}
static size_t count_definitions_of(const MirFunction *function, int vreg){
    size_t count = 0;
    for (size_t b = 0; b < function->block_count; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            if (block->instructions[i].destination == vreg)
                count++;
        }
    }
    return count;
}
static size_t replace_uses_of(MirFunction *function, int from, int to){
    size_t replaced = 0;
    for (size_t b = 0; b < function->block_count; b++){
        MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            MirInstruction *instruction = &block->instructions[i];
            if (instruction->source1 == from){
                instruction->source1 = to;
                replaced++;
            }
            if (instruction->source2 == from){
                instruction->source2 = to;
                replaced++;
            }
            for (size_t a = 0; a < instruction->argument_count; a++){
                if (instruction->arguments && instruction->arguments[a] == from){
                    instruction->arguments[a] = to;
                    replaced++;
                }
            }
        }
    }
    return replaced;
}
static MirSsaStatus copy_propagate(MirFunction *function){
    int max_vreg = compute_max_vreg(function);
    size_t *def_counts = NULL;
    long long *def_pos = NULL;
    MirSsaStatus status = build_def_counts(function, max_vreg, &def_counts, &def_pos);
    if (status != MIR_SSA_OK)
        return status;
    int changed = 1;
    while (changed){
        changed = 0;
        for (size_t b = 0; b < function->block_count; b++){
            MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                MirInstruction *instruction = &block->instructions[i];
                if (instruction->op != MIR_MOV)
                    continue;
                int dest = instruction->destination;
                int source = instruction->source1;
                if (dest < 0 || source < 0 || dest == source)
                    continue;
                if (!def_counts || dest > max_vreg || source > max_vreg ||
                    def_counts[dest] != 1 || def_counts[source] != 1)
                    continue;
                long long source_pos = def_pos[source];
                long long dest_pos = (long long)(block->start_index + i);
                if (source_pos < 0 || source_pos >= dest_pos)
                    continue;
                if (replace_uses_of(function, dest, source))
                    changed = 1;
            }
        }
    }
    free(def_counts);
    free(def_pos);
    /* Dead MOV sweep: maintained use counts make each check O(1)
     * and exactly mirror a fresh recount after every removal
     * (removing an instruction decrements its operands' counts);
     * survivors are compacted in one pass instead of memmove per
     * removal. */
    size_t *use_counts = NULL;
    status = build_use_counts(function, max_vreg, &use_counts);
    if (status != MIR_SSA_OK)
        return status;
    for (size_t b = 0; b < function->block_count; b++){
        MirBasicBlock *block = &function->blocks[b];
        size_t kept = 0;
        for (size_t i = 0; i < block->instruction_count; i++){
            MirInstruction *instruction = &block->instructions[i];
            int dead = instruction->op == MIR_MOV && instruction->destination >= 0 &&
                instruction->destination <= max_vreg && use_counts &&
                use_counts[instruction->destination] == 0;
            if (dead){
                decrement_use_counts(instruction, use_counts, max_vreg);
                free(instruction->name);
                free(instruction->arguments);
            } else {
                if (kept != i)
                    block->instructions[kept] = block->instructions[i];
                kept++;
            }
        }
        block->instruction_count = kept;
    }
    free(use_counts);
    return MIR_SSA_OK;
}
typedef struct {
    int dest;
    MirOp op;
    int source1;
    int source2;
    int64_t int_value;
    double float_value;
    MirValueKind kind;
    BinaryOp binary_op;
    size_t block;
    size_t index;
} CseCandidate;
static int cse_is_pure(MirOp op){
    switch (op){
    case MIR_CONST_INT:
    case MIR_CONST_FLOAT:
    case MIR_MOV:
    case MIR_NEG:
    case MIR_NOT:
    case MIR_ADD:
    case MIR_SUB:
    case MIR_MUL:
    case MIR_CMP:
    case MIR_AND:
    case MIR_OR:
    case MIR_FTOI:
    case MIR_ITOF:
    case MIR_BTOI:
    case MIR_ITOB:
    case MIR_TRUNC32:
    case MIR_TRUNC:
        return 1;
    default:
        return 0;
    }
}
static int cse_is_two_source(MirOp op){
    switch (op){
    case MIR_ADD:
    case MIR_SUB:
    case MIR_MUL:
    case MIR_CMP:
    case MIR_AND:
    case MIR_OR:
        return 1;
    default:
        return 0;
    }
}
static int compute_max_vreg(const MirFunction *function);
static MirSsaStatus ssa_cse_and_dce(SsaFunction *ctx){
    MirFunction *function = ctx->function;
    size_t n = function->block_count;
    int max_vreg = compute_max_vreg(function);
    size_t *def_counts = NULL;
    if (max_vreg >= 0){
        def_counts = calloc((size_t)max_vreg + 1, sizeof(*def_counts));
        if (!def_counts)
            return MIR_SSA_OUT_OF_MEMORY;
        for (size_t b = 0; b < n; b++){
            const MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                int dest = block->instructions[i].destination;
                if (dest >= 0 && dest <= max_vreg)
                    def_counts[dest]++;
            }
        }
    }
    int changed = 1;
    while (changed){
        changed = 0;
        CseCandidate *candidates = NULL;
        size_t candidate_count = 0;
        size_t candidate_capacity = 0;
        MirSsaStatus status = MIR_SSA_OK;
        for (size_t b = 0; b < n && status == MIR_SSA_OK; b++){
            if (!ctx->reachable[b])
                continue;
            MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                MirInstruction *instruction = &block->instructions[i];
                if (!cse_is_pure(instruction->op) || instruction->destination < 0)
                    continue;
                /* Constants are excluded: they rematerialize for
                 * free at each use, and CSE-ing them creates long
                 * live ranges that exhaust registers (and break
                 * rewrite temp selection on large literal blocks). */
                if (instruction->op == MIR_CONST_INT || instruction->op == MIR_CONST_FLOAT)
                    continue;
                int dest = instruction->destination;
                if ((def_counts ? def_counts[dest] != 1 : count_definitions_of(function, dest) != 1))
                    continue;
                const CseCandidate *match = NULL;
                if (instruction->op != MIR_CONST_INT && instruction->op != MIR_CONST_FLOAT &&
                    (def_counts && instruction->source1 >= 0 && instruction->source1 <= max_vreg ? def_counts[instruction->source1] == 1 : count_definitions_of(function, instruction->source1) == 1) &&
                    (!cse_is_two_source(instruction->op) ||
                     (def_counts && instruction->source2 >= 0 && instruction->source2 <= max_vreg ? def_counts[instruction->source2] == 1 : count_definitions_of(function, instruction->source2) == 1))){
                    for (size_t c = 0; c < candidate_count; c++){
                        const CseCandidate *cand = &candidates[c];
                        if (cand->op != instruction->op || cand->kind != instruction->kind ||
                            cand->source1 != instruction->source1 || cand->source2 != instruction->source2)
                            continue;
                        if (instruction->op == MIR_CMP && cand->binary_op != instruction->binary_op)
                            continue;
                        if (instruction->op == MIR_CONST_INT && cand->int_value != instruction->int_value)
                            continue;
                        if (instruction->op == MIR_CONST_FLOAT &&
                            memcmp(&cand->float_value, &instruction->float_value, sizeof(double)) != 0)
                            continue;
                        /* Same-block CSE only: the candidate was
                         * appended earlier in this sweep of this
                         * block, so it dominates the match and its
                         * live range stays local to the block. */
                        int dominates = cand->block == b;
                        if (!dominates || cand->dest == dest)
                            continue;
                        if ((def_counts && cand->dest >= 0 && cand->dest <= max_vreg ? def_counts[cand->dest] != 1 : count_definitions_of(function, cand->dest) != 1))
                            continue;
                        int stale = 0;
                        for (size_t cb = 0; cb < function->block_count && !stale; cb++){
                            const MirBasicBlock *cblock = &function->blocks[cb];
                            for (size_t ci = 0; ci < cblock->instruction_count; ci++){
                                const MirInstruction *current = &cblock->instructions[ci];
                                if (current->destination != cand->dest)
                                    continue;
                                if (current->op != cand->op || current->kind != cand->kind ||
                                    current->source1 != cand->source1 || current->source2 != cand->source2)
                                    stale = 1;
                            }
                        }
                        if (stale)
                            continue;
                        match = cand;
                        break;
                    }
                }
                if (instruction->op == MIR_CONST_INT || instruction->op == MIR_CONST_FLOAT){
                    for (size_t c = 0; c < candidate_count; c++){
                        const CseCandidate *cand = &candidates[c];
                        if (cand->op != instruction->op || cand->kind != instruction->kind)
                            continue;
                        if (instruction->op == MIR_CONST_INT && cand->int_value != instruction->int_value)
                            continue;
                        if (instruction->op == MIR_CONST_FLOAT &&
                            memcmp(&cand->float_value, &instruction->float_value, sizeof(double)) != 0)
                            continue;
                        /* Same-block CSE only: the candidate was
                         * appended earlier in this sweep of this
                         * block, so it dominates the match and its
                         * live range stays local to the block. */
                        int dominates = cand->block == b;
                        if (!dominates || cand->dest == dest)
                            continue;
                        if ((def_counts && cand->dest >= 0 && cand->dest <= max_vreg ? def_counts[cand->dest] != 1 : count_definitions_of(function, cand->dest) != 1))
                            continue;
                        match = cand;
                        break;
                    }
                }
                if (match){
                    int replacement = match->dest;
                    if (replace_uses_of(function, dest, replacement))
                        changed = 1;
                    continue;
                }
                if (candidate_count == candidate_capacity){
                    size_t next = candidate_capacity ? candidate_capacity * 2 : 32;
                    CseCandidate *grown = realloc(candidates, next * sizeof(*grown));
                    if (!grown){
                        status = MIR_SSA_OUT_OF_MEMORY;
                        break;
                    }
                    candidates = grown;
                    candidate_capacity = next;
                }
                CseCandidate *cand = &candidates[candidate_count++];
                cand->dest = dest;
                cand->op = instruction->op;
                cand->source1 = instruction->source1;
                cand->source2 = instruction->source2;
                cand->int_value = instruction->int_value;
                cand->float_value = instruction->float_value;
                cand->kind = instruction->kind;
                cand->binary_op = instruction->binary_op;
                cand->block = b;
                cand->index = i;
            }
        }
        free(candidates);
        if (status != MIR_SSA_OK){
            free(def_counts);
            return status;
        }
    }
    {
        /* Dead pure-instruction sweep with maintained use counts
         * and one-pass compaction (see copy_propagate). Counts are
         * built from the post-CSE instruction list; max_vreg still
         * bounds every vreg because CSE only substitutes existing
         * vregs. */
        size_t *use_counts = NULL;
        MirSsaStatus use_status = build_use_counts(function, max_vreg, &use_counts);
        if (use_status != MIR_SSA_OK){
            free(def_counts);
            return use_status;
        }
        for (size_t b = 0; b < n; b++){
            MirBasicBlock *block = &function->blocks[b];
            size_t kept = 0;
            for (size_t i = 0; i < block->instruction_count; i++){
                MirInstruction *instruction = &block->instructions[i];
                int dead = cse_is_pure(instruction->op) && instruction->destination >= 0 &&
                    instruction->destination <= max_vreg && use_counts &&
                    use_counts[instruction->destination] == 0;
                if (dead){
                    decrement_use_counts(instruction, use_counts, max_vreg);
                    free(instruction->name);
                    free(instruction->arguments);
                    free(instruction->argument_sizes);
                    free(instruction->argument_classes);
                } else {
                    if (kept != i)
                        block->instructions[kept] = block->instructions[i];
                    kept++;
                }
            }
            block->instruction_count = kept;
        }
        free(use_counts);
    }
    free(def_counts);
    return MIR_SSA_OK;
}
static int compute_max_vreg(const MirFunction *function){
    int max_vreg = -1;
    for (size_t p = 0; p < function->parameter_count; p++){
        if (function->parameters[p].vreg > max_vreg)
            max_vreg = function->parameters[p].vreg;
    }
    for (size_t b = 0; b < function->block_count; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirInstruction *instruction = &block->instructions[i];
            if (instruction->destination > max_vreg)
                max_vreg = instruction->destination;
            if (instruction->source1 > max_vreg)
                max_vreg = instruction->source1;
            if (instruction->source2 > max_vreg)
                max_vreg = instruction->source2;
            for (size_t a = 0; a < instruction->argument_count; a++){
                if (instruction->arguments && instruction->arguments[a] > max_vreg)
                    max_vreg = instruction->arguments[a];
            }
        }
    }
    return max_vreg;
}
typedef struct {
    int known;
    MirValueKind kind;
    int64_t integer;
    double floating;
} ConstVal;
static int const_truthy(const ConstVal *value){
    return value->kind == MIR_VALUE_FLOAT ? value->floating != 0.0 : value->integer != 0;
}
static int const_operand(const size_t *def_counts, const ConstVal *values, int max_vreg, int vreg, ConstVal *out){
    if (!def_counts || vreg < 0 || vreg > max_vreg || !values[vreg].known)
        return 0;
    if (def_counts[vreg] != 1)
        return 0;
    *out = values[vreg];
    return 1;
}
static void record_const(ConstVal *values, int vreg, MirValueKind kind, int64_t integer, double floating, int *changed){
    ConstVal *slot = &values[vreg];
    if (slot->known)
        return;
    slot->known = 1;
    slot->kind = kind;
    slot->integer = integer;
    slot->floating = floating;
    *changed = 1;
}
static void become_const_int(MirInstruction *instruction, int64_t value, MirValueKind kind){
    free(instruction->name);
    instruction->name = NULL;
    instruction->op = MIR_CONST_INT;
    instruction->int_value = value;
    instruction->kind = kind;
    instruction->source1 = -1;
    instruction->source2 = -1;
}
static void become_const_float(MirInstruction *instruction, double value){
    free(instruction->name);
    instruction->name = NULL;
    instruction->op = MIR_CONST_FLOAT;
    instruction->float_value = value;
    instruction->kind = MIR_VALUE_FLOAT;
    instruction->source1 = -1;
    instruction->source2 = -1;
}
static MirSsaStatus ssa_constant_fold(MirFunction *function){
    int max_vreg = compute_max_vreg(function);
    if (max_vreg < 0)
        return MIR_SSA_OK;
    ConstVal *values = calloc((size_t)max_vreg + 1, sizeof(*values));
    if (!values)
        return MIR_SSA_OUT_OF_MEMORY;
    size_t *def_counts = NULL;
    MirSsaStatus def_status = build_def_counts(function, max_vreg, &def_counts, NULL);
    if (def_status != MIR_SSA_OK){
        free(values);
        return def_status;
    }
    int changed = 1;
    while (changed){
        changed = 0;
        for (size_t b = 0; b < function->block_count; b++){
            MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                MirInstruction *instruction = &block->instructions[i];
                int dest = instruction->destination;
                if (dest < 0 || dest > max_vreg)
                    continue;
                int single = def_counts[dest] == 1;
                if (instruction->op == MIR_CONST_INT){
                    if (single)
                        record_const(values, dest,
                            instruction->kind == MIR_VALUE_BOOL ? MIR_VALUE_BOOL : MIR_VALUE_INT,
                            instruction->int_value, 0.0, &changed);
                    continue;
                }
                if (instruction->op == MIR_CONST_FLOAT){
                    if (single)
                        record_const(values, dest, MIR_VALUE_FLOAT, 0, instruction->float_value, &changed);
                    continue;
                }
                ConstVal left;
                ConstVal right;
                if (instruction->op == MIR_MOV){
                    if (single && const_operand(def_counts, values, max_vreg, instruction->source1, &left))
                        record_const(values, dest, left.kind, left.integer, left.floating, &changed);
                    continue;
                }
                int two = instruction->op == MIR_ADD || instruction->op == MIR_SUB ||
                    instruction->op == MIR_MUL || instruction->op == MIR_CMP ||
                    instruction->op == MIR_AND || instruction->op == MIR_OR;
                int one = instruction->op == MIR_NEG || instruction->op == MIR_NOT ||
                    instruction->op == MIR_FTOI || instruction->op == MIR_ITOF ||
                    instruction->op == MIR_BTOI || instruction->op == MIR_ITOB ||
                    instruction->op == MIR_TRUNC || instruction->op == MIR_TRUNC32;
                if (!two && !one)
                    continue;
                if (!const_operand(def_counts, values, max_vreg, instruction->source1, &left))
                    continue;
                if (two && !const_operand(def_counts, values, max_vreg, instruction->source2, &right))
                    continue;
                int folded = 0;
                switch (instruction->op){
                case MIR_ADD:
                case MIR_SUB:
                case MIR_MUL:
                    if (left.kind == MIR_VALUE_FLOAT && right.kind == MIR_VALUE_FLOAT){
                        double result = instruction->op == MIR_ADD ? left.floating + right.floating
                            : instruction->op == MIR_SUB ? left.floating - right.floating
                            : left.floating * right.floating;
                        if (isfinite(result)){
                            become_const_float(instruction, result);
                            folded = 1;
                        }
                    } else if (left.kind == right.kind){
                        uint64_t result = instruction->op == MIR_ADD
                            ? (uint64_t)left.integer + (uint64_t)right.integer
                            : instruction->op == MIR_SUB ? (uint64_t)left.integer - (uint64_t)right.integer
                            : (uint64_t)left.integer * (uint64_t)right.integer;
                        int64_t signed_result;
                        memcpy(&signed_result, &result, sizeof(signed_result));
                        if (left.kind == MIR_VALUE_BOOL)
                            signed_result = signed_result != 0;
                        become_const_int(instruction, signed_result, left.kind);
                        folded = 1;
                    }
                    break;
                case MIR_AND:
                case MIR_OR: {
                    int outcome = instruction->op == MIR_AND
                        ? const_truthy(&left) && const_truthy(&right)
                        : const_truthy(&left) || const_truthy(&right);
                    if (left.kind == MIR_VALUE_FLOAT && right.kind == MIR_VALUE_FLOAT){
                        become_const_float(instruction, outcome ? 1.0 : 0.0);
                    } else if (left.kind == right.kind){
                        become_const_int(instruction, outcome ? 1 : 0, instruction->kind);
                    } else {
                        break;
                    }
                    folded = 1;
                    break;
                }
                case MIR_CMP: {
                    int outcome = 0;
                    if (left.kind == MIR_VALUE_FLOAT && right.kind == MIR_VALUE_FLOAT){
                        switch (instruction->binary_op){
                        case BINARY_EQ: outcome = left.floating == right.floating; break;
                        case BINARY_NE: outcome = left.floating != right.floating; break;
                        case BINARY_LT: outcome = left.floating < right.floating; break;
                        case BINARY_LE: outcome = left.floating <= right.floating; break;
                        case BINARY_GT: outcome = left.floating > right.floating; break;
                        case BINARY_GE: outcome = left.floating >= right.floating; break;
                        default: break;
                        }
                    } else if (left.kind == right.kind){
                        switch (instruction->binary_op){
                        case BINARY_EQ: outcome = left.integer == right.integer; break;
                        case BINARY_NE: outcome = left.integer != right.integer; break;
                        case BINARY_LT: outcome = left.integer < right.integer; break;
                        case BINARY_LE: outcome = left.integer <= right.integer; break;
                        case BINARY_GT: outcome = left.integer > right.integer; break;
                        case BINARY_GE: outcome = left.integer >= right.integer; break;
                        default: break;
                        }
                    } else {
                        break;
                    }
                    become_const_int(instruction, outcome ? 1 : 0, instruction->kind);
                    folded = 1;
                    break;
                }
                case MIR_NEG:
                    if (left.kind == MIR_VALUE_BOOL){
                        become_const_int(instruction, left.integer == 0, MIR_VALUE_BOOL);
                        folded = 1;
                    } else if (left.kind == MIR_VALUE_INT){
                        uint64_t result = 0ULL - (uint64_t)left.integer;
                        int64_t signed_result;
                        memcpy(&signed_result, &result, sizeof(signed_result));
                        become_const_int(instruction, signed_result, MIR_VALUE_INT);
                        folded = 1;
                    } else if (isfinite(-left.floating)){
                        become_const_float(instruction, -left.floating);
                        folded = 1;
                    }
                    break;
                case MIR_NOT:
                    if (left.kind == MIR_VALUE_BOOL){
                        become_const_int(instruction, left.integer == 0, MIR_VALUE_BOOL);
                    } else if (left.kind == MIR_VALUE_INT){
                        become_const_int(instruction, left.integer == 0, MIR_VALUE_INT);
                    } else {
                        become_const_float(instruction, left.floating == 0.0 ? 1.0 : 0.0);
                    }
                    folded = 1;
                    break;
                case MIR_FTOI:
                    if (left.kind == MIR_VALUE_FLOAT && isfinite(left.floating) &&
                        left.floating < 9223372036854775808.0 && left.floating >= -9223372036854775808.0){
                        become_const_int(instruction, (int64_t)left.floating, MIR_VALUE_INT);
                        folded = 1;
                    }
                    break;
                case MIR_ITOF:
                    if (left.kind == MIR_VALUE_INT || left.kind == MIR_VALUE_BOOL){
                        become_const_float(instruction,
                            left.kind == MIR_VALUE_BOOL ? (left.integer ? 1.0 : 0.0) : (double)left.integer);
                        folded = 1;
                    }
                    break;
                case MIR_BTOI:
                    if (left.kind == MIR_VALUE_BOOL){
                        become_const_int(instruction, left.integer != 0, MIR_VALUE_INT);
                        folded = 1;
                    }
                    break;
                case MIR_ITOB:
                    become_const_int(instruction, const_truthy(&left) ? 1 : 0, MIR_VALUE_BOOL);
                    folded = 1;
                    break;
                case MIR_TRUNC32:
                    if (left.kind == MIR_VALUE_INT){
                        uint32_t bits = (uint32_t)left.integer;
                        int64_t truncated = bits <= 2147483647u ? (int64_t)bits : (int64_t)bits - 4294967296LL;
                        become_const_int(instruction, truncated, MIR_VALUE_INT);
                        folded = 1;
                    }
                    break;
                case MIR_TRUNC:
                    if (left.kind == MIR_VALUE_INT){
                        int width = (int)(instruction->int_value & 0xFF);
                        int is_unsigned = (int)((instruction->int_value >> 8) & 1);
                        if (width >= 1 && width <= 64){
                            uint64_t bits = (uint64_t)left.integer & (width >= 64 ? ~0ULL : ((1ULL << width) - 1ULL));
                            int64_t truncated = is_unsigned ? (int64_t)bits
                                : (width < 64 && (bits & (1ULL << (width - 1)))) ? (int64_t)(bits | ~((1ULL << width) - 1ULL)) : (int64_t)bits;
                            become_const_int(instruction, truncated, MIR_VALUE_INT);
                            folded = 1;
                        }
                    }
                    break;
                default:
                    break;
                }
                if (folded){
                    changed = 1;
                    if (single){
                        if (instruction->op == MIR_CONST_FLOAT)
                            record_const(values, dest, MIR_VALUE_FLOAT, 0, instruction->float_value, &changed);
                        else
                            record_const(values, dest, instruction->kind, instruction->int_value, 0.0, &changed);
                    }
                }
            }
        }
    }
    free(def_counts);
    free(values);
    return MIR_SSA_OK;
}
static MirSsaStatus ssa_build_function(const MirModule *module, MirFunction *function){
    SsaFunction ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.function = function;
    ctx.slot_count = function->slot_count;
    ctx.status = MIR_SSA_OK;
    ctx.next_vreg = compute_max_vreg(function);
    size_t n = function->block_count;
    if (!n)
        return MIR_SSA_INVALID_MODULE;
    ctx.reachable = calloc(n, sizeof(*ctx.reachable));
    ctx.eligible = calloc(ctx.slot_count ? ctx.slot_count : 1, sizeof(*ctx.eligible));
    ctx.stacks = calloc(ctx.slot_count ? ctx.slot_count : 1, sizeof(*ctx.stacks));
    if (!ctx.reachable || !ctx.eligible || !ctx.stacks){
        ctx.status = MIR_SSA_OUT_OF_MEMORY;
        goto done;
    }
    compute_reachable(&ctx);
    if (ctx.status == MIR_SSA_OK)
        ctx.status = compute_dominators(&ctx);
    if (ctx.status == MIR_SSA_OK && !compute_eligibility(module, &ctx) && ctx.status == MIR_SSA_OK)
        goto done;
    if (ctx.status == MIR_SSA_OK){
        for (size_t sl = 0; sl < ctx.slot_count && ctx.status == MIR_SSA_OK; sl++){
            if (ctx.eligible[sl])
                ctx.status = place_phis(&ctx, sl);
        }
    }
    if (ctx.status == MIR_SSA_OK){
        for (size_t p = 0; p < function->parameter_count; p++){
            int sl = -1;
            for (size_t s = 0; s < ctx.slot_count; s++){
                if (function->slots[s].variable_id == function->parameters[p].variable_id)
                    sl = (int)s;
            }
            if (sl >= 0 && ctx.eligible[sl] && !stack_push(&ctx.stacks[sl], function->parameters[p].vreg))
                ctx.status = MIR_SSA_OUT_OF_MEMORY;
        }
    }
    if (ctx.status == MIR_SSA_OK)
        rename_block(&ctx, 0);
    if (ctx.status == MIR_SSA_OK)
        ctx.status = prune_dead_phis(&ctx);
    if (ctx.status == MIR_SSA_OK){
        size_t position = 0;
        for (size_t b = 0; b < n; b++){
            function->blocks[b].start_index = position;
            position += function->blocks[b].instruction_count;
            function->blocks[b].end_index = position;
        }
        ctx.status = copy_propagate(function);
        if (ctx.status == MIR_SSA_OK)
            ctx.status = ssa_cse_and_dce(&ctx);
        if (ctx.status == MIR_SSA_OK)
            ctx.status = ssa_constant_fold(function);
        if (ctx.status == MIR_SSA_OK){
            size_t folded_position = 0;
            for (size_t b = 0; b < n; b++){
                function->blocks[b].start_index = folded_position;
                folded_position += function->blocks[b].instruction_count;
                function->blocks[b].end_index = folded_position;
            }
            ctx.status = copy_propagate(function);
            if (ctx.status == MIR_SSA_OK)
                ctx.status = ssa_cse_and_dce(&ctx);
        }
    }
    if (ctx.status == MIR_SSA_OK){
        size_t position = 0;
        for (size_t b = 0; b < n; b++){
            function->blocks[b].start_index = position;
            position += function->blocks[b].instruction_count;
            function->blocks[b].end_index = position;
        }
    }
done:
    for (size_t sl = 0; sl < ctx.slot_count; sl++)
        free(ctx.stacks ? ctx.stacks[sl].values : NULL);
    free(ctx.stacks);
    free(ctx.eligible);
    free(ctx.reachable);
    free(ctx.dominates);
    free(ctx.dominance_frontier);
    free(ctx.idom);
    free(ctx.phis);
    return ctx.status;
}
MirSsaStatus mir_ssa_build(MirModule *module){
    if (!module)
        return MIR_SSA_INVALID_MODULE;
    if (mir_validate(module) != MIR_VALID_OK)
        return MIR_SSA_INVALID_MODULE;
    for (size_t f = 0; f < module->function_count; f++){
        MirSsaStatus status = ssa_build_function(module, &module->functions[f]);
        if (status != MIR_SSA_OK)
            return status;
    }
    return MIR_SSA_OK;
}
MirSsaStatus mir_ssa_validate(const MirModule *module){
    if (!module)
        return MIR_SSA_INVALID_MODULE;
    if (mir_validate(module) != MIR_VALID_OK)
        return MIR_SSA_NOT_SSA;
    for (size_t f = 0; f < module->function_count; f++){
        const MirFunction *function = &module->functions[f];
        for (size_t b = 0; b < function->block_count; b++){
            const MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                const MirInstruction *phi = &block->instructions[i];
                if (phi->op != MIR_PHI)
                    continue;
                int dest = phi->destination;
                for (size_t p = 0; p < function->parameter_count; p++){
                    if (function->parameters[p].vreg == dest)
                        return MIR_SSA_NOT_SSA;
                }
                size_t defs = 0;
                for (size_t ob = 0; ob < function->block_count; ob++){
                    const MirBasicBlock *other_block = &function->blocks[ob];
                    for (size_t oi = 0; oi < other_block->instruction_count; oi++){
                        if (other_block->instructions[oi].destination == dest)
                            defs++;
                    }
                }
                if (defs != 1)
                    return MIR_SSA_NOT_SSA;
                for (size_t a = 0; a < phi->argument_count; a++){
                    if (!phi->arguments || phi->arguments[a] < 0)
                        return MIR_SSA_NOT_SSA;
                }
            }
        }
    }
    return MIR_SSA_OK;
}
static MirSsaStatus eliminate_phis_function(MirFunction *function){
    size_t n = function->block_count;
    if (!n)
        return MIR_SSA_OK;
    unsigned char *reachable = calloc(n, sizeof(*reachable));
    size_t *stack = malloc(n * sizeof(*stack));
    if (!reachable || !stack){
        free(reachable);
        free(stack);
        return MIR_SSA_OUT_OF_MEMORY;
    }
    size_t depth = 0;
    reachable[0] = 1;
    stack[depth++] = 0;
    while (depth){
        size_t current = stack[--depth];
        const MirBasicBlock *block = &function->blocks[current];
        for (size_t s = 0; s < block->successor_count; s++){
            int target = block_index_of(function, block->successor_ids[s]);
            if (target >= 0 && !reachable[target]){
                reachable[target] = 1;
                stack[depth++] = (size_t)target;
            }
        }
    }
    free(stack);
    int next_vreg = compute_max_vreg(function);
    MirSsaStatus status = MIR_SSA_OK;
    for (size_t b = 0; b < n && status == MIR_SSA_OK; b++){
        MirBasicBlock *block = &function->blocks[b];
        size_t phi_count = 0;
        while (phi_count < block->instruction_count && block->instructions[phi_count].op == MIR_PHI)
            phi_count++;
        if (!phi_count)
            continue;
        int *dests = malloc(phi_count * sizeof(*dests));
        MirValueKind *kinds = malloc(phi_count * sizeof(*kinds));
        if (!dests || !kinds){
            free(dests);
            free(kinds);
            status = MIR_SSA_OUT_OF_MEMORY;
            break;
        }
        for (size_t i = 0; i < phi_count; i++){
            dests[i] = block->instructions[i].destination;
            kinds[i] = block->instructions[i].kind;
        }
        for (size_t pi = 0; pi < block->predecessor_count && status == MIR_SSA_OK; pi++){
            int pred = block_index_of(function, block->predecessor_ids[pi]);
            if (pred < 0)
                continue;
            if (!reachable[pred])
                continue;
            int *temps = malloc(phi_count * sizeof(*temps));
            if (!temps){
                status = MIR_SSA_OUT_OF_MEMORY;
                break;
            }
            for (size_t i = 0; i < phi_count; i++){
                int arg = block->instructions[i].arguments[pi];
                if (arg < 0)
                    status = MIR_SSA_NOT_SSA;
                if (next_vreg == INT_MAX)
                    status = MIR_SSA_OUT_OF_MEMORY;
                temps[i] = ++next_vreg;
            }
            if (status == MIR_SSA_OK){
                MirBasicBlock *pred_block = &function->blocks[pred];
                size_t insert_at = pred_block->instruction_count - 1;
                size_t line = pred_block->instructions[insert_at].line;
                MirInstruction *grown = realloc(pred_block->instructions,
                    (pred_block->instruction_count + 2 * phi_count) * sizeof(*grown));
                if (!grown){
                    status = MIR_SSA_OUT_OF_MEMORY;
                } else {
                    pred_block->instructions = grown;
                    memmove(&pred_block->instructions[insert_at + 2 * phi_count],
                            &pred_block->instructions[insert_at],
                            sizeof(*grown));
                    for (size_t i = 0; i < phi_count; i++){
                        MirInstruction *stage = &pred_block->instructions[insert_at + i];
                        MirInstruction *commit = &pred_block->instructions[insert_at + phi_count + i];
                        memset(stage, 0, sizeof(*stage));
                        stage->op = MIR_MOV;
                        stage->destination = temps[i];
                        stage->source1 = block->instructions[i].arguments[pi];
                        stage->source2 = -1;
                        stage->slot_id = -1;
                        stage->label_id = -1;
                        stage->function_id = -1;
                        stage->kind = kinds[i];
                        stage->line = line;
                        memset(commit, 0, sizeof(*commit));
                        commit->op = MIR_MOV;
                        commit->destination = dests[i];
                        commit->source1 = temps[i];
                        commit->source2 = -1;
                        commit->slot_id = -1;
                        commit->label_id = -1;
                        commit->function_id = -1;
                        commit->kind = kinds[i];
                        commit->line = line;
                    }
                    pred_block->instruction_count += 2 * phi_count;
                }
            }
            free(temps);
        }
        free(dests);
        free(kinds);
        if (status != MIR_SSA_OK)
            break;
        for (size_t i = 0; i < phi_count; i++)
            free(block->instructions[i].arguments);
        memmove(&block->instructions[0], &block->instructions[phi_count],
                (block->instruction_count - phi_count) * sizeof(*block->instructions));
        block->instruction_count -= phi_count;
    }
    free(reachable);
    if (status != MIR_SSA_OK)
        return status;
    size_t position = 0;
    for (size_t b = 0; b < n; b++){
        function->blocks[b].start_index = position;
        position += function->blocks[b].instruction_count;
        function->blocks[b].end_index = position;
    }
    return MIR_SSA_OK;
}
MirSsaStatus mir_ssa_eliminate_phis(MirModule *module){
    if (!module)
        return MIR_SSA_INVALID_MODULE;
    MirSsaStatus checked = mir_ssa_validate(module);
    if (checked != MIR_SSA_OK)
        return checked;
    for (size_t f = 0; f < module->function_count; f++){
        MirSsaStatus status = eliminate_phis_function(&module->functions[f]);
        if (status != MIR_SSA_OK)
            return status;
    }
    return MIR_SSA_OK;
}

/* ---- Non-negativity (sign) interval analysis (Round 10) ----
 * Computes an interval [lo,hi] per vreg by ascending fixpoint
 * with widening, then marks each defining instruction whose
 * destination interval is proved >= 0. Consumers (signed magic
 * division) may then skip absolute-value/sign corrections.
 * Wrapping arithmetic is modeled exactly: results that would
 * overflow widen to the full range instead of wrapping. */
typedef struct {
    int64_t lo;
    int64_t hi;
    int init;
} SignRange;
static SignRange sr_top(void){
    SignRange r;
    r.lo = INT64_MIN;
    r.hi = INT64_MAX;
    r.init = 1;
    return r;
}
static SignRange sr_const(int64_t v){
    SignRange r;
    r.lo = v;
    r.hi = v;
    r.init = 1;
    return r;
}
static SignRange sr_uninit(void){
    SignRange r;
    r.lo = 0;
    r.hi = 0;
    r.init = 0;
    return r;
}
static int sr_single(const SignRange *r, int64_t *out){
    if (r->init && r->lo == r->hi){
        *out = r->lo;
        return 1;
    }
    return 0;
}
static int64_t sr_add_checked(int64_t a, int64_t b, int *overflow){
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)){
        *overflow = 1;
        return 0;
    }
    *overflow = 0;
    return a + b;
}
static int64_t sr_mul_checked(int64_t a, int64_t b, int *overflow){
    *overflow = 0;
    if (a == 0 || b == 0)
        return 0;
    if (a == -1 && b == INT64_MIN){
        *overflow = 1;
        return 0;
    }
    if (b == -1 && a == INT64_MIN){
        *overflow = 1;
        return 0;
    }
    if (a > 0){
        if (b > 0){
            if (a > INT64_MAX / b)
                *overflow = 1;
        } else if (b < INT64_MIN / a){
            *overflow = 1;
        }
    } else {
        if (b > 0){
            if (a < INT64_MIN / b)
                *overflow = 1;
        } else if (a < INT64_MAX / b){
            *overflow = 1;
        }
    }
    return *overflow ? 0 : a * b;
}
static int cmp_ints_sign(const void *a, const void *b){
    int left = *(const int *)a;
    int right = *(const int *)b;
    return (left > right) - (left < right);
}
typedef struct {
    const int *ids;
    size_t count;
    SignRange *ranges;
} SignDomain;
static int sign_column(const SignDomain *domain, int vreg){
    size_t low = 0;
    size_t high = domain->count;
    while (low < high){
        size_t mid = low + (high - low) / 2;
        if (domain->ids[mid] == vreg)
            return (int)mid;
        if (domain->ids[mid] < vreg)
            low = mid + 1;
        else
            high = mid;
    }
    return -1;
}
static SignRange sign_range_of(const SignDomain *domain, int vreg){
    int column = sign_column(domain, vreg);
    if (column < 0)
        return sr_top();
    return domain->ranges[column];
}
static SignRange sign_transfer(const SignDomain *domain, const MirInstruction *instruction){
    SignRange a = sign_range_of(domain, instruction->source1);
    SignRange b = sign_range_of(domain, instruction->source2);
    int64_t av = 0;
    int64_t bv = 0;
    int a_single = sr_single(&a, &av);
    int b_single = sr_single(&b, &bv);
    switch (instruction->op){
    case MIR_CONST_INT:
        return sr_const(instruction->int_value);
    case MIR_CONST_FLOAT:
        return sr_top();
    case MIR_MOV:
        return a;
    case MIR_PHI: {
        SignRange result = sr_uninit();
        int have = 0;
        for (size_t i = 0; i < instruction->argument_count; i++){
            SignRange arg = sign_range_of(domain, instruction->arguments[i]);
            if (!arg.init)
                continue;
            if (!have){
                result = arg;
                have = 1;
            } else {
                if (arg.lo < result.lo)
                    result.lo = arg.lo;
                if (arg.hi > result.hi)
                    result.hi = arg.hi;
            }
        }
        return have ? result : sr_uninit();
    }
    case MIR_ADD: {
        if (!a.init || !b.init)
            return sr_uninit();
        int of_lo = 0;
        int of_hi = 0;
        SignRange r;
        int64_t lo = sr_add_checked(a.lo, b.lo, &of_lo);
        int64_t hi = sr_add_checked(a.hi, b.hi, &of_hi);
        r.lo = of_lo ? INT64_MIN : lo;
        r.hi = of_hi ? INT64_MAX : hi;
        r.init = 1;
        return r;
    }
    case MIR_SUB: {
        if (!a.init || !b.init)
            return sr_uninit();
        int of_lo = 0;
        int of_hi = 0;
        SignRange r;
        /* Negating INT64_MIN is UB; handle extremes directly. */
        if (b.hi == INT64_MIN)
            of_lo = 1;
        int64_t lo = sr_add_checked(a.lo, b.hi == INT64_MIN ? 0 : -b.hi, &of_lo);
        if (b.lo == INT64_MIN)
            of_hi = 1;
        int64_t hi = sr_add_checked(a.hi, b.lo == INT64_MIN ? 0 : -b.lo, &of_hi);
        r.lo = of_lo ? INT64_MIN : lo;
        r.hi = of_hi ? INT64_MAX : hi;
        r.init = 1;
        return r;
    }
    case MIR_MUL: {
        if ((a_single && av == 0) || (b_single && bv == 0))
            return sr_const(0);
        if (!a.init || !b.init)
            return sr_uninit();
        int64_t corners[4];
        int64_t vals[4] = {a.lo, a.hi, a.lo, a.hi};
        int64_t vals2[4] = {b.lo, b.lo, b.hi, b.hi};
        int any_overflow = 0;
        for (int i = 0; i < 4; i++){
            int of = 0;
            corners[i] = sr_mul_checked(vals[i], vals2[i], &of);
            if (of)
                any_overflow = 1;
        }
        if (any_overflow)
            return sr_top();
        SignRange r;
        r.lo = corners[0];
        r.hi = corners[0];
        for (int i = 1; i < 4; i++){
            if (corners[i] < r.lo)
                r.lo = corners[i];
            if (corners[i] > r.hi)
                r.hi = corners[i];
        }
        r.init = 1;
        return r;
    }
    case MIR_DIV: {
        if (!a.init || !b.init)
            return sr_uninit();
        if (b.lo <= 0 && b.hi >= 0)
            return sr_top();
        SignRange r;
        r.lo = INT64_MAX;
        r.hi = INT64_MIN;
        int64_t vals[4] = {a.lo, a.hi, a.lo, a.hi};
        int64_t vals2[4] = {b.lo, b.lo, b.hi, b.hi};
        for (int i = 0; i < 4; i++){
            if (vals[i] == INT64_MIN && vals2[i] == -1)
                return sr_top();
            int64_t q = vals[i] / vals2[i];
            if (q < r.lo)
                r.lo = q;
            if (q > r.hi)
                r.hi = q;
        }
        r.init = 1;
        return r;
    }
    case MIR_MOD: {
        if (!a.init || !b.init)
            return sr_uninit();
        uint64_t dmax = 0;
        if (b.lo >= 0){
            dmax = (uint64_t)b.hi;
        } else if (b.hi <= 0){
            if (b.lo == INT64_MIN)
                return sr_top();
            dmax = (uint64_t)(-b.lo);
        }
        if (!dmax)
            return sr_top();
        SignRange r;
        r.init = 1;
        if (a.lo >= 0){
            r.lo = 0;
            r.hi = dmax - 1 > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)(dmax - 1);
        } else if (a.hi <= 0){
            r.lo = dmax - 1 > (uint64_t)INT64_MAX ? INT64_MIN : -(int64_t)(dmax - 1);
            r.hi = 0;
        } else {
            r.lo = dmax - 1 > (uint64_t)INT64_MAX ? INT64_MIN : -(int64_t)(dmax - 1);
            r.hi = dmax - 1 > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)(dmax - 1);
        }
        return r;
    }
    case MIR_CMP:
    case MIR_BTOI:
    case MIR_ITOB:
        { SignRange r = {0, 1, 1}; return r; }
    case MIR_AND: {
        if ((a_single && av == 0) || (b_single && bv == 0))
            return sr_const(0);
        if (a_single && av > 0){
            SignRange r = {0, av, 1};
            return r;
        }
        if (b_single && bv > 0){
            SignRange r = {0, bv, 1};
            return r;
        }
        if (a.init && b.init && a.lo >= 0 && b.lo >= 0){
            SignRange r = {0, a.hi < b.hi ? a.hi : b.hi, 1};
            return r;
        }
        return sr_top();
    }
    case MIR_OR: {
        if (a.init && b.init && a.lo >= 0 && b.lo >= 0){
            SignRange r;
            int of = 0;
            int64_t hi = sr_add_checked(a.hi, b.hi, &of);
            r.lo = 0;
            r.hi = of ? INT64_MAX : hi;
            r.init = 1;
            return r;
        }
        return sr_top();
    }
    case MIR_NEG: {
        if (!a.init)
            return sr_uninit();
        if (a_single)
            return av == INT64_MIN ? sr_top() : sr_const(-av);
        SignRange r;
        r.lo = a.hi == INT64_MIN ? INT64_MIN : -a.hi;
        r.hi = a.lo == INT64_MIN ? INT64_MAX : -a.lo;
        r.init = 1;
        return r;
    }
    case MIR_NOT:
        { SignRange r = {0, 1, 1}; return r; }
    case MIR_TRUNC32: {
        if (a_single)
            return sr_const((int64_t)(int32_t)av);
        if (!a.init)
            return sr_uninit();
        SignRange r;
        if (a.lo >= INT32_MIN && a.hi <= INT32_MAX)
            return a;
        r.lo = INT32_MIN;
        r.hi = INT32_MAX;
        r.init = 1;
        return r;
    }
    case MIR_TRUNC: {
        int width = (int)(instruction->int_value & 0xFF);
        int is_unsigned = (int)((instruction->int_value >> 8) & 1);
        if (a_single){
            uint64_t mask = width >= 64 ? ~0ULL : ((1ULL << width) - 1ULL);
            uint64_t bits = (uint64_t)av & mask;
            int64_t v;
            if (is_unsigned)
                v = width >= 64 ? av : (int64_t)bits;
            else if (width >= 64)
                v = av;
            else if (bits & (1ULL << (width - 1)))
                v = (int64_t)(bits | ~mask);
            else
                v = (int64_t)bits;
            return sr_const(v);
        }
        if (!a.init)
            return sr_uninit();
        if (is_unsigned){
            SignRange r;
            r.lo = 0;
            r.hi = width >= 64 ? INT64_MAX : (int64_t)((1ULL << width) - 1ULL);
            if (a.lo >= 0 && a.hi <= r.hi)
                return a;
            r.init = 1;
            return r;
        }
        if (width < 64){
            int64_t lo_bound = -(int64_t)(1ULL << (width - 1));
            int64_t hi_bound = (int64_t)((1ULL << (width - 1)) - 1ULL);
            if (a.lo >= lo_bound && a.hi <= hi_bound)
                return a;
            SignRange r = {lo_bound, hi_bound, 1};
            return r;
        }
        return sr_top();
    }
    case MIR_ADDR:
    case MIR_FUNC_ADDR:
    case MIR_STR_ADDR: {
        SignRange r = {0, INT64_MAX, 1};
        return r;
    }
    default:
        return sr_top();
    }
}
static void sign_push_id(int **ids, size_t *count, size_t *capacity, int id){
    if (id < 0)
        return;
    if (*count == *capacity){
        size_t next = *capacity ? *capacity * 2 : 64;
        int *grown = realloc(*ids, next * sizeof(*grown));
        if (!grown)
            return;
        *ids = grown;
        *capacity = next;
    }
    (*ids)[(*count)++] = id;
}
void mir_analyze_nonneg(MirModule *module){
    if (!module)
        return;
    for (size_t f = 0; f < module->function_count; f++){
        MirFunction *function = &module->functions[f];
        for (size_t b = 0; b < function->block_count; b++)
            for (size_t i = 0; i < function->blocks[b].instruction_count; i++)
                function->blocks[b].instructions[i].known_nonneg = 0;
        int *ids = NULL;
        size_t id_count = 0;
        size_t id_capacity = 0;
        for (size_t p = 0; p < function->parameter_count; p++)
            sign_push_id(&ids, &id_count, &id_capacity, function->parameters[p].vreg);
        for (size_t b = 0; b < function->block_count; b++){
            const MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                const MirInstruction *instruction = &block->instructions[i];
                sign_push_id(&ids, &id_count, &id_capacity, instruction->destination);
                sign_push_id(&ids, &id_count, &id_capacity, instruction->source1);
                sign_push_id(&ids, &id_count, &id_capacity, instruction->source2);
                for (size_t a = 0; a < instruction->argument_count; a++)
                    sign_push_id(&ids, &id_count, &id_capacity, instruction->arguments[a]);
            }
        }
        if (!id_count){
            free(ids);
            continue;
        }
        qsort(ids, id_count, sizeof(*ids), cmp_ints_sign);
        size_t unique = 0;
        for (size_t i = 0; i < id_count; i++)
            if (i == 0 || ids[i] != ids[i - 1])
                ids[unique++] = ids[i];
        id_count = unique;
        SignRange *ranges = calloc(id_count, sizeof(*ranges));
        if (!ranges){
            free(ids);
            continue;
        }
        SignDomain domain;
        domain.ids = ids;
        domain.count = id_count;
        domain.ranges = ranges;
        for (size_t p = 0; p < function->parameter_count; p++){
            int column = sign_column(&domain, function->parameters[p].vreg);
            if (column >= 0)
                ranges[column] = sr_top();
        }
        int converged = 0;
        for (int round = 0; round < 200; round++){
            int changed = 0;
            for (size_t b = 0; b < function->block_count; b++){
                MirBasicBlock *block = &function->blocks[b];
                for (size_t i = 0; i < block->instruction_count; i++){
                    MirInstruction *instruction = &block->instructions[i];
                    if (instruction->destination < 0)
                        continue;
                    int column = sign_column(&domain, instruction->destination);
                    if (column < 0)
                        continue;
                    SignRange nr = sign_transfer(&domain, instruction);
                    if (!nr.init)
                        continue;
                    SignRange *cur = &ranges[column];
                    if (!cur->init){
                        *cur = nr;
                        changed = 1;
                        continue;
                    }
                    int64_t nlo = nr.lo < cur->lo ? nr.lo : cur->lo;
                    int64_t nhi = nr.hi > cur->hi ? nr.hi : cur->hi;
                    if (round >= 8){
                        if (nlo < cur->lo)
                            nlo = INT64_MIN;
                        if (nhi > cur->hi)
                            nhi = INT64_MAX;
                    }
                    if (nlo != cur->lo || nhi != cur->hi){
                        cur->lo = nlo;
                        cur->hi = nhi;
                        changed = 1;
                    }
                }
            }
            if (!changed){
                converged = 1;
                break;
            }
        }
        if (!converged){
            for (size_t i = 0; i < id_count; i++)
                ranges[i] = sr_top();
        }
        for (size_t b = 0; b < function->block_count; b++){
            MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                MirInstruction *instruction = &block->instructions[i];
                if (instruction->destination < 0 || instruction->kind == MIR_VALUE_FLOAT)
                    continue;
                int column = sign_column(&domain, instruction->destination);
                if (column >= 0 && ranges[column].init && ranges[column].lo >= 0)
                    instruction->known_nonneg = 1;
            }
        }
        free(ranges);
        free(ids);
    }
}

