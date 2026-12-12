/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mir_interference.h"
#include "mir_liveness.h"
typedef struct {
    int a;
    int b;
} EdgePair;
static int compare_pairs(const void *a, const void *b);
static int compare_moves(const void *a, const void *b){
    const MirMovePreference *left = a;
    const MirMovePreference *right = b;
    if (left->destination != right->destination)
        return left->destination < right->destination ? -1 : 1;
    if (left->source != right->source)
        return left->source < right->source ? -1 : 1;
    return 0;
}
static int compare_pairs(const void *a, const void *b){
    const EdgePair *left = a;
    const EdgePair *right = b;
    if (left->a != right->a)
        return left->a < right->a ? -1 : 1;
    if (left->b != right->b)
        return left->b < right->b ? -1 : 1;
    return 0;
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
static int node_column(const MirFunctionLiveness *function, int vreg){
    size_t low = 0;
    size_t high = function->register_count;
    while (low < high){
        size_t mid = low + (high - low) / 2;
        if (function->registers[mid].vreg == vreg)
            return (int)mid;
        if (function->registers[mid].vreg < vreg)
            low = mid + 1;
        else
            high = mid;
    }
    return -1;
}
static MirInterferenceStatus push_pair(EdgePair **pairs, size_t *count, size_t *capacity, int a, int b){
    if (a == b)
        return MIR_INTERFERE_OK;
    if (a > b){
        int swap = a;
        a = b;
        b = swap;
    }
    if (*count == *capacity){
        size_t next_capacity = *capacity ? *capacity * 2 : 64;
        if (next_capacity < *capacity || next_capacity > SIZE_MAX / sizeof(**pairs))
            return MIR_INTERFERE_OUT_OF_MEMORY;
        EdgePair *next = realloc(*pairs, next_capacity * sizeof(**pairs));
        if (!next)
            return MIR_INTERFERE_OUT_OF_MEMORY;
        *pairs = next;
        *capacity = next_capacity;
    }
    (*pairs)[(*count)++] = (EdgePair){a, b};
    return MIR_INTERFERE_OK;
}
static MirInterferenceStatus push_move(MirMovePreference **moves, size_t *count, size_t *capacity, int destination, int source){
    if (destination == source)
        return MIR_INTERFERE_OK;
    if (*count == *capacity){
        size_t next_capacity = *capacity ? *capacity * 2 : 16;
        if (next_capacity < *capacity || next_capacity > SIZE_MAX / sizeof(**moves))
            return MIR_INTERFERE_OUT_OF_MEMORY;
        MirMovePreference *next = realloc(*moves, next_capacity * sizeof(**moves));
        if (!next)
            return MIR_INTERFERE_OUT_OF_MEMORY;
        *moves = next;
        *capacity = next_capacity;
    }
    (*moves)[(*count)++] = (MirMovePreference){destination, source};
    return MIR_INTERFERE_OK;
}
static MirInterferenceStatus build_reachable(const MirFunction *function, unsigned char **reachable_out){
    size_t count = function->block_count;
    *reachable_out = NULL;
    if (!count)
        return MIR_INTERFERE_OK;
    unsigned char *reachable = calloc(count, sizeof(*reachable));
    size_t *stack = malloc(count * sizeof(*stack));
    if (!reachable || !stack){
        free(reachable);
        free(stack);
        return MIR_INTERFERE_OUT_OF_MEMORY;
    }
    size_t depth = 0;
    stack[depth++] = 0;
    reachable[0] = 1;
    while (depth){
        size_t current = stack[--depth];
        const MirBasicBlock *block = &function->blocks[current];
        for (size_t s = 0; s < block->successor_count; s++){
            int target = block->successor_ids[s];
            if (target < 0 || (size_t)target >= count){
                free(reachable);
                free(stack);
                return MIR_INTERFERE_INVALID_MIR;
            }
            if (!reachable[target]){
                reachable[target] = 1;
                stack[depth++] = (size_t)target;
            }
        }
    }
    free(stack);
    *reachable_out = reachable;
    return MIR_INTERFERE_OK;
}
static MirInterferenceStatus build_function(const MirFunction *function, const MirFunctionLiveness *live, MirFunctionInterference *out){
    memset(out, 0, sizeof(*out));
    out->function_id = function->id;
    EdgePair *pairs = NULL;
    size_t pair_count = 0;
    size_t pair_capacity = 0;
    MirMovePreference *moves = NULL;
    size_t move_count = 0;
    size_t move_capacity = 0;
    unsigned char *reachable = NULL;
    MirInterferenceStatus status = build_reachable(function, &reachable);
    /* Registers live at entry (the parameters) are live together. */
    if (status == MIR_INTERFERE_OK && function->block_count && live->block_count){
        const MirRegisterSet *entry = &live->blocks[0].live_in;
        for (size_t i = 0; i < entry->register_count && status == MIR_INTERFERE_OK; i++){
            for (size_t j = i + 1; j < entry->register_count && status == MIR_INTERFERE_OK; j++){
                int a = node_column(live, entry->registers[i]);
                int b = node_column(live, entry->registers[j]);
                if (a < 0 || b < 0)
                    status = MIR_INTERFERE_INVALID_MIR;
                else
                    status = push_pair(&pairs, &pair_count, &pair_capacity, a, b);
            }
        }
    }
    for (size_t b = 0; b < function->block_count && status == MIR_INTERFERE_OK; b++){
        if (reachable && !reachable[b])
            continue;
        const MirBasicBlock *block = &function->blocks[b];
        const MirBlockLiveness *block_live = &live->blocks[b];
        for (size_t i = 0; i < block->instruction_count && status == MIR_INTERFERE_OK; i++){
            const MirInstruction *instruction = &block->instructions[i];
            if (instruction->op == MIR_MOV)
                status = push_move(&moves, &move_count, &move_capacity, instruction->destination, instruction->source1);
            if (status != MIR_INTERFERE_OK || !is_definition_op(instruction->op))
                continue;
            int definition = node_column(live, instruction->destination);
            if (definition < 0){
                status = MIR_INTERFERE_INVALID_MIR;
                break;
            }
            int move_source = instruction->op == MIR_MOV ? node_column(live, instruction->source1) : -1;
            const MirRegisterSet *live_after = &block_live->instructions[i].live_after;
            for (size_t r = 0; r < live_after->register_count && status == MIR_INTERFERE_OK; r++){
                int other = node_column(live, live_after->registers[r]);
                if (other < 0){
                    status = MIR_INTERFERE_INVALID_MIR;
                    break;
                }
                if (other == move_source)
                    continue;
                status = push_pair(&pairs, &pair_count, &pair_capacity, definition, other);
            }
        }
    }
    free(reachable);
    if (status != MIR_INTERFERE_OK){
        free(pairs);
        free(moves);
        return status;
    }
    if (pair_count > 1)
        qsort(pairs, pair_count, sizeof(*pairs), compare_pairs);
    size_t unique_pairs = 0;
    for (size_t i = 0; i < pair_count; i++){
        if (i == 0 || pairs[i].a != pairs[i - 1].a || pairs[i].b != pairs[i - 1].b)
            pairs[unique_pairs++] = pairs[i];
    }
    pair_count = unique_pairs;
    if (move_count > 1)
        qsort(moves, move_count, sizeof(*moves), compare_moves);
    size_t unique_moves = 0;
    for (size_t i = 0; i < move_count; i++){
        if (i == 0 || moves[i].destination != moves[i - 1].destination || moves[i].source != moves[i - 1].source)
            moves[unique_moves++] = moves[i];
    }
    move_count = unique_moves;
    out->moves = moves;
    out->move_count = move_count;
    out->edge_count = pair_count;
    if (live->register_count){
        out->nodes = calloc(live->register_count, sizeof(*out->nodes));
        if (!out->nodes){
            free(pairs);
            free(moves);
            out->moves = NULL;
            out->move_count = 0;
            return MIR_INTERFERE_OUT_OF_MEMORY;
        }
        out->node_count = live->register_count;
        for (size_t i = 0; i < live->register_count; i++)
            out->nodes[i].vreg = live->registers[i].vreg;
        size_t *fill = calloc(live->register_count, sizeof(*fill));
        if (!fill){
            free(pairs);
            free(out->nodes);
            free(out->moves);
            memset(out, 0, sizeof(*out));
            return MIR_INTERFERE_OUT_OF_MEMORY;
        }
        for (size_t i = 0; i < pair_count; i++){
            out->nodes[pairs[i].a].neighbor_count++;
            out->nodes[pairs[i].b].neighbor_count++;
        }
        int failed = 0;
        for (size_t i = 0; i < live->register_count; i++){
            if (!out->nodes[i].neighbor_count)
                continue;
            out->nodes[i].neighbors = malloc(out->nodes[i].neighbor_count * sizeof(*out->nodes[i].neighbors));
            if (!out->nodes[i].neighbors){
                failed = 1;
                break;
            }
        }
        if (!failed){
            for (size_t i = 0; i < pair_count; i++){
                int a = pairs[i].a;
                int b = pairs[i].b;
                out->nodes[a].neighbors[fill[a]++] = live->registers[b].vreg;
                out->nodes[b].neighbors[fill[b]++] = live->registers[a].vreg;
            }
        }
        free(fill);
        free(pairs);
        if (failed){
            for (size_t i = 0; i < live->register_count; i++)
                free(out->nodes[i].neighbors);
            free(out->nodes);
            free(out->moves);
            memset(out, 0, sizeof(*out));
            return MIR_INTERFERE_OUT_OF_MEMORY;
        }
        return MIR_INTERFERE_OK;
    }
    free(pairs);
    return MIR_INTERFERE_OK;
}
MirInterferenceStatus mir_interference_build(const MirModule *module, MirInterference **out_graph){
    if (out_graph)
        *out_graph = NULL;
    if (!module || !out_graph)
        return MIR_INTERFERE_INVALID_MODULE;
    MirLiveness *live = NULL;
    MirLivenessStatus live_status = mir_liveness_analyze(module, &live);
    if (live_status == MIR_LIVENESS_OUT_OF_MEMORY)
        return MIR_INTERFERE_OUT_OF_MEMORY;
    if (live_status == MIR_LIVENESS_INVALID_MODULE)
        return MIR_INTERFERE_INVALID_MODULE;
    if (live_status != MIR_LIVENESS_OK)
        return MIR_INTERFERE_INVALID_MIR;
    MirInterferenceStatus status = mir_interference_build_with_live(module, live, out_graph);
    mir_liveness_free(live);
    return status;
}
MirInterferenceStatus mir_interference_build_with_live(const MirModule *module, const MirLiveness *live, MirInterference **out_graph){
    if (out_graph)
        *out_graph = NULL;
    if (!module || !live || !out_graph)
        return MIR_INTERFERE_INVALID_MODULE;
    if (live->function_count != module->function_count)
        return MIR_INTERFERE_INVALID_MODULE;
    MirInterference *graph = calloc(1, sizeof(*graph));
    if (!graph)
        return MIR_INTERFERE_OUT_OF_MEMORY;
    if (module->function_count){
        graph->functions = calloc(module->function_count, sizeof(*graph->functions));
        if (!graph->functions){
            free(graph);
            return MIR_INTERFERE_OUT_OF_MEMORY;
        }
        graph->function_count = module->function_count;
    }
    for (size_t i = 0; i < module->function_count; i++){
        MirInterferenceStatus status = build_function(&module->functions[i], &live->functions[i], &graph->functions[i]);
        if (status != MIR_INTERFERE_OK){
            mir_interference_free(graph);
            return status;
        }
    }
    *out_graph = graph;
    return MIR_INTERFERE_OK;
}
void mir_interference_free(MirInterference *graph){
    if (!graph)
        return;
    if (graph->functions){
        for (size_t i = 0; i < graph->function_count; i++){
            MirFunctionInterference *function = &graph->functions[i];
            if (function->nodes){
                for (size_t n = 0; n < function->node_count; n++)
                    free(function->nodes[n].neighbors);
                free(function->nodes);
            }
            free(function->moves);
        }
        free(graph->functions);
    }
    free(graph);
}
static const MirInterferenceNode *find_node(const MirFunctionInterference *function, int vreg){
    size_t low = 0;
    size_t high = function->node_count;
    while (low < high){
        size_t mid = low + (high - low) / 2;
        if (function->nodes[mid].vreg == vreg)
            return &function->nodes[mid];
        if (function->nodes[mid].vreg < vreg)
            low = mid + 1;
        else
            high = mid;
    }
    return NULL;
}
int mir_interference_has_edge(const MirFunctionInterference *function, int vreg_a, int vreg_b){
    if (!function)
        return -1;
    const MirInterferenceNode *node = find_node(function, vreg_a);
    if (!node || !find_node(function, vreg_b))
        return -1;
    size_t low = 0;
    size_t high = node->neighbor_count;
    while (low < high){
        size_t mid = low + (high - low) / 2;
        if (node->neighbors[mid] == vreg_b)
            return 1;
        if (node->neighbors[mid] < vreg_b)
            low = mid + 1;
        else
            high = mid;
    }
    return 0;
}
int mir_interference_degree(const MirFunctionInterference *function, int vreg){
    if (!function)
        return -1;
    const MirInterferenceNode *node = find_node(function, vreg);
    if (!node)
        return -1;
    return (int)node->neighbor_count;
}
const char *mir_interference_status_string(MirInterferenceStatus status){
    switch (status){
    case MIR_INTERFERE_OK: return "ok";
    case MIR_INTERFERE_INVALID_MODULE: return "invalid module";
    case MIR_INTERFERE_INVALID_MIR: return "invalid MIR";
    case MIR_INTERFERE_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
