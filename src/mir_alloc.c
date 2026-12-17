/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mir_alloc.h"
#include "mir_interference.h"
#include "mir_interference.h"
#include "mir_interference.h"
#include "mir_liveness.h"
#include "mir_validate.h"
static double mir_profile_now(void){
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
static int mir_profile_enabled(void){
    static int enabled = -1;
    if (enabled < 0)
        enabled = getenv("NOLL_PROFILE") != NULL;
    return enabled;
}
typedef struct {
    int column;
    int vreg;
    int kind;
    size_t start;
    size_t end;
    /* Live segments from liveness; when segment_count is 0 the
     * interval uses the single hull range [start, end) (dead
     * definitions synthesized by compute_hull). */
    const MirLiveSegment *segments;
    size_t segment_count;
    int physical_index;
    int spill_slot;
    int next_on_phys;
    /* Live across at least one call instruction: prefer a
     * callee-saved holder so no per-call preservation is needed. */
    int crosses_call;
    /* Sorted use positions (instruction indexes) for next-use
     * spill selection; points into a flat array owned by
     * allocate_function. */
    const size_t *uses;
    size_t use_count;
} Interval;
typedef struct {
    size_t end;
    int slot;
} SpilledEntry;
static int compare_intervals(const void *a, const void *b){
    const Interval *left = a;
    const Interval *right = b;
    if (left->start != right->start)
        return left->start < right->start ? -1 : 1;
    if (left->vreg != right->vreg)
        return left->vreg < right->vreg ? -1 : 1;
    return 0;
}
typedef struct {
    int vreg;
    int index;
} VregIndex;
static int compare_vreg_index(const void *a, const void *b){
    const VregIndex *left = a;
    const VregIndex *right = b;
    if (left->vreg != right->vreg)
        return left->vreg < right->vreg ? -1 : 1;
    return 0;
}
static int vreg_index_lookup(const VregIndex *index, size_t count, int vreg){
    size_t low = 0;
    size_t high = count;
    while (low < high){
        size_t mid = low + (high - low) / 2;
        if (index[mid].vreg == vreg)
            return index[mid].index;
        if (index[mid].vreg < vreg)
            low = mid + 1;
        else
            high = mid;
    }
    return -1;
}
static int compare_moves_by_source(const void *a, const void *b){
    const MirMovePreference *left = a;
    const MirMovePreference *right = b;
    if (left->source != right->source)
        return left->source < right->source ? -1 : 1;
    if (left->destination != right->destination)
        return left->destination < right->destination ? -1 : 1;
    return 0;
}
/* Number of uses at or after `from`: the static spill-cost
 * proxy. Long-lived values used constantly (e.g. a promoted
 * pointer parameter in a loop) score high and are preserved;
 * single-use constants score low and are spilled first. */
static size_t interval_remaining_uses(const Interval *interval, size_t from){
    /* Loop-depth-weighted remaining uses: a use inside a loop
     * costs 2^depth reloads dynamically, estimated statically
     * with saturation. Falls back to plain counts when weights
     * are unavailable. */
    size_t low = 0;
    size_t high = interval->use_count;
    while (low < high){
        size_t mid = low + (high - low) / 2;
        if (interval->uses[mid] < from)
            low = mid + 1;
        else
            high = mid;
    }
    return interval->use_count - low;
}
static int compare_assignments(const void *a, const void *b){
    const MirVRegAssignment *left = a;
    const MirVRegAssignment *right = b;
    if (left->vreg != right->vreg)
        return left->vreg < right->vreg ? -1 : 1;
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
static int live_column(const MirFunctionLiveness *function, int vreg){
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
static int kind_of(const MirFunctionLiveness *live, const int *kinds, int vreg){
    int column = live_column(live, vreg);
    return column >= 0 ? kinds[column] : -1;
}
static int expected_dest_kind(const MirModule *module, const MirFunction *function, const MirInstruction *instruction, const MirFunctionLiveness *live, const int *kinds){
    int source1 = instruction->source1 >= 0 ? kind_of(live, kinds, instruction->source1) : -1;
    int source2 = instruction->source2 >= 0 ? kind_of(live, kinds, instruction->source2) : -1;
    switch (instruction->op){
    case MIR_CONST_INT: return instruction->kind == MIR_VALUE_BOOL ? MIR_VALUE_BOOL : MIR_VALUE_INT;
    case MIR_CONST_FLOAT: return MIR_VALUE_FLOAT;
    case MIR_MOV: return source1;
    case MIR_LOAD:
        for (size_t i = 0; i < function->slot_count; i++){
            if (function->slots[i].slot_id == instruction->slot_id)
                return (int)function->slots[i].kind;
        }
        return -1;
    case MIR_NEG:
    case MIR_NOT:
        return source1;
    case MIR_ADD:
    case MIR_SUB:
    case MIR_MUL:
    case MIR_DIV:
    case MIR_AND:
    case MIR_OR:
        if (source1 < 0 || source2 < 0)
            return -1;
        return source1 == source2 ? source1 : -2;
    case MIR_MOD:
        if (source1 < 0 || source2 < 0)
            return -1;
        return source1 == MIR_VALUE_INT && source2 == MIR_VALUE_INT ? MIR_VALUE_INT : -2;
    case MIR_POW:
        if (source1 < 0 || source2 < 0)
            return -1;
        return source1 == MIR_VALUE_FLOAT && source2 == MIR_VALUE_FLOAT ? MIR_VALUE_FLOAT : -2;
    case MIR_PHI: return (int)instruction->kind;
    case MIR_CMP: return instruction->kind == MIR_VALUE_BOOL ? MIR_VALUE_BOOL : MIR_VALUE_INT;
    case MIR_FTOI: return source1 == MIR_VALUE_FLOAT ? MIR_VALUE_INT : (source1 < 0 ? -1 : -2);
    case MIR_ITOF: return source1 == MIR_VALUE_INT || source1 == MIR_VALUE_BOOL ? MIR_VALUE_FLOAT : (source1 < 0 ? -1 : -2);
    case MIR_BTOI: return source1 == MIR_VALUE_BOOL ? MIR_VALUE_INT : (source1 < 0 ? -1 : -2);
    case MIR_ITOB: return source1 == MIR_VALUE_INT || source1 == MIR_VALUE_FLOAT ? MIR_VALUE_BOOL : (source1 < 0 ? -1 : -2);
    case MIR_TRUNC32:
    case MIR_TRUNC: return source1 == MIR_VALUE_INT ? MIR_VALUE_INT : (source1 < 0 ? -1 : -2);
    case MIR_ADDR: return MIR_VALUE_INT;
    case MIR_STR_ADDR: return MIR_VALUE_INT;
    case MIR_FUNC_ADDR: return MIR_VALUE_INT;
    case MIR_LOAD_MEM: return (int)instruction->kind;
    case MIR_INDIRECT_CALL:
        return (int)instruction->kind;
    case MIR_CALL:
        if (instruction->function_id == -1 && instruction->name && strcmp(instruction->name, "alloc") == 0){
            return MIR_VALUE_INT;
        }
        if (instruction->function_id == -2){
            return (int)instruction->kind;
        }
        if (instruction->function_id >= 0){
            for (size_t i = 0; i < module->function_count; i++){
                if (module->functions[i].id == instruction->function_id)
                    return (int)module->functions[i].return_kind;
            }
            return -1;
        }
        return MIR_VALUE_FLOAT;
    default:
        return -1;
    }
}
static MirAllocStatus compute_kinds(const MirModule *module, const MirFunction *function, const MirFunctionLiveness *live, int *kinds){
    for (size_t i = 0; i < live->register_count; i++)
        kinds[i] = -1;
    for (size_t i = 0; i < function->parameter_count; i++){
        int column = live_column(live, function->parameters[i].vreg);
        if (column < 0)
            return MIR_ALLOC_INVALID_MIR;
        kinds[column] = (int)function->parameters[i].kind;
    }
    int changed = 1;
    while (changed){
        changed = 0;
        for (size_t b = 0; b < function->block_count; b++){
            const MirBasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                const MirInstruction *instruction = &block->instructions[i];
                if (!is_definition_op(instruction->op))
                    continue;
                int column = live_column(live, instruction->destination);
                if (column < 0)
                    continue;
                int expected = expected_dest_kind(module, function, instruction, live, kinds);
                if (expected == -2)
                    return MIR_ALLOC_INVALID_MIR;
                if (expected < 0)
                    continue;
                if (kinds[column] < 0){
                    kinds[column] = expected;
                    changed = 1;
                } else if (kinds[column] != expected) {
                    return MIR_ALLOC_INVALID_MIR;
                }
            }
        }
    }
    for (size_t i = 0; i < live->register_count; i++){
        if (kinds[i] < 0)
            kinds[i] = MIR_VALUE_FLOAT;
    }
    return MIR_ALLOC_OK;
}
/* Per-column first/last definition spans, built in one instruction
 * scan. Dead definitions have no live segments, but each definition
 * still writes the register at its position and can destroy a value
 * assigned the same physical register, so the hull must span from
 * the first to the last definition. The former per-register rescan
 * of all instructions was O(registers x instructions). */
typedef struct {
    size_t *first;
    size_t *last_end;
    unsigned char *has;
} DefSpans;
static void def_spans_free(DefSpans *spans){
    free(spans->first);
    free(spans->last_end);
    free(spans->has);
    memset(spans, 0, sizeof(*spans));
}
static MirAllocStatus build_def_spans(const MirFunction *function, const MirFunctionLiveness *live, DefSpans *spans){
    memset(spans, 0, sizeof(*spans));
    size_t count = live->register_count;
    if (!count)
        return MIR_ALLOC_OK;
    spans->first = calloc(count, sizeof(*spans->first));
    spans->last_end = calloc(count, sizeof(*spans->last_end));
    spans->has = calloc(count, sizeof(*spans->has));
    if (!spans->first || !spans->last_end || !spans->has){
        def_spans_free(spans);
        return MIR_ALLOC_OUT_OF_MEMORY;
    }
    for (size_t b = 0; b < function->block_count; b++){
        const MirBasicBlock *block = &function->blocks[b];
        for (size_t i = 0; i < block->instruction_count; i++){
            const MirInstruction *instruction = &block->instructions[i];
            int definition = -1;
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
            case MIR_CALL:
            case MIR_FUNC_ADDR:
    case MIR_STR_ADDR:
            case MIR_PHI:
            case MIR_INDIRECT_CALL:
                definition = instruction->destination;
                break;
            default:
                break;
            }
            if (definition < 0)
                continue;
            int column = live_column(live, definition);
            if (column < 0)
                continue;
            size_t position = block->start_index + i;
            if (!spans->has[column] || position < spans->first[column])
                spans->first[column] = position;
            if (!spans->has[column] || position + 1 > spans->last_end[column])
                spans->last_end[column] = position + 1;
            spans->has[column] = 1;
        }
    }
    return MIR_ALLOC_OK;
}
static void compute_hull(const MirRegisterLiveness *reg, int column, const DefSpans *spans, size_t *start, size_t *end){
    if (reg->segment_count){
        *start = reg->segments[0].start;
        *end = reg->segments[reg->segment_count - 1].end;
        return;
    }
    size_t first = reg->first_definition > 0 ? (size_t)reg->first_definition : 0;
    size_t last = first;
    if (spans && column >= 0 && spans->has[column]){
        if (spans->first[column] < first)
            first = spans->first[column];
        if (spans->last_end[column] > last)
            last = spans->last_end[column];
    }
    *start = first;
    *end = last;
}
static int ranges_overlap(size_t a_start, size_t a_end, size_t b_start, size_t b_end){
    return a_start < b_end && b_start < a_end;
}
static int segments_overlap(const MirLiveSegment *a_segments, size_t a_count, size_t a_start, size_t a_end,
                            const MirLiveSegment *b_segments, size_t b_count, size_t b_start, size_t b_end){
    if (!a_count && !b_count)
        return ranges_overlap(a_start, a_end, b_start, b_end);
    if (!a_count){
        for (size_t i = 0; i < b_count; i++){
            if (ranges_overlap(a_start, a_end, b_segments[i].start, b_segments[i].end))
                return 1;
        }
        return 0;
    }
    if (!b_count){
        for (size_t i = 0; i < a_count; i++){
            if (ranges_overlap(a_segments[i].start, a_segments[i].end, b_start, b_end))
                return 1;
        }
        return 0;
    }
    for (size_t i = 0; i < a_count; i++){
        for (size_t j = 0; j < b_count; j++){
            if (ranges_overlap(a_segments[i].start, a_segments[i].end, b_segments[j].start, b_segments[j].end))
                return 1;
        }
    }
    return 0;
}
static int intervals_overlap(const Interval *left, const Interval *right){
    return segments_overlap(left->segments, left->segment_count, left->start, left->end,
                            right->segments, right->segment_count, right->start, right->end);
}
static const MirInstruction *instruction_at_position(const MirInstruction *const *by_position, size_t position_count, size_t position){
    return position < position_count ? by_position[position] : NULL;
}
static int pair_touch_safe(const MirInstruction *const *by_position, size_t position_count, const Interval *left, const Interval *right){
    for (size_t i = 0; i < left->segment_count; i++){
        for (size_t j = 0; j < right->segment_count; j++){
            size_t start = left->segments[i].start > right->segments[j].start ? left->segments[i].start : right->segments[j].start;
            size_t end = left->segments[i].end < right->segments[j].end ? left->segments[i].end : right->segments[j].end;
            for (size_t pos = start; pos < end; pos++){
                const MirInstruction *instruction = instruction_at_position(by_position, position_count, pos);
                if (!instruction)
                    return 0;
                int safe = (instruction->destination == left->vreg && instruction->source1 == right->vreg) ||
                    (instruction->destination == right->vreg && instruction->source1 == left->vreg);
                if (!safe)
                    return 0;
            }
        }
    }
    return 1;
}
static int dsu_find(int *parent, int value){
    while (parent[value] != value){
        parent[value] = parent[parent[value]];
        value = parent[value];
    }
    return value;
}
static MirAllocStatus validate_pool(const MirRegisterPool *pool){
    if (!pool)
        return MIR_ALLOC_INVALID_POOL;
    if (pool->register_count && !pool->registers)
        return MIR_ALLOC_INVALID_POOL;
    for (size_t i = 0; i < pool->register_count; i++){
        const MirPhysicalRegister *reg = &pool->registers[i];
        if (reg->id < 0 || (reg->kind != MIR_VALUE_INT && reg->kind != MIR_VALUE_FLOAT))
            return MIR_ALLOC_INVALID_POOL;
        for (size_t j = 0; j < i; j++){
            if (pool->registers[j].id == reg->id)
                return MIR_ALLOC_INVALID_POOL;
        }
    }
    return MIR_ALLOC_OK;
}
static int pool_kind_for(int kind){
    return kind == MIR_VALUE_BOOL ? MIR_VALUE_INT : kind;
}
/* Direct neighbor search: graph nodes are stored in live-register
 * column order (mir_interference_build_with_live), so the current
 * interval's node is nodes[column] and its sorted neighbor list can
 * be binary-searched for the other vreg without two node bsearches
 * per pair through mir_interference_has_edge. Falls back to the
 * public lookup if the node does not line up. */
static int graph_edge_direct(const MirFunctionInterference *graph, const Interval *current, int other_vreg){
    if (current->column >= 0 && (size_t)current->column < graph->node_count &&
        graph->nodes[current->column].vreg == current->vreg){
        const MirInterferenceNode *node = &graph->nodes[current->column];
        size_t low = 0;
        size_t high = node->neighbor_count;
        while (low < high){
            size_t mid = low + (high - low) / 2;
            if (node->neighbors[mid] == other_vreg)
                return 1;
            if (node->neighbors[mid] < other_vreg)
                low = mid + 1;
            else
                high = mid;
        }
        return 0;
    }
    return mir_interference_has_edge(graph, current->vreg, other_vreg) == 1;
}
static int phys_list_conflicts_with_graph(const MirFunctionInterference *graph, const Interval *intervals, const int *phys_head, int physical_index, const Interval *current, int exclude_index){
    if (!graph || !phys_head)
        return 0;
    for (int idx = phys_head[physical_index]; idx >= 0; idx = intervals[idx].next_on_phys){
        if (idx == exclude_index)
            continue;
        if (intervals[idx].physical_index == physical_index &&
            graph_edge_direct(graph, current, intervals[idx].vreg))
            return 1;
    }
    return 0;
}
static int find_free_physical(const MirRegisterPool *pool, const Interval *intervals, const size_t *active, size_t active_count, int kind, const Interval *current, const int *group_parent, int current_index, const MirFunctionInterference *graph, const int *phys_head, const size_t *phys_active_count, int prefer_callee){
    kind = pool_kind_for(kind);
    for (int pass = 0; pass < 2; pass++){
        if (pass == 1 && !prefer_callee)
            break;
        for (size_t p = 0; p < pool->register_count; p++){
            if ((int)pool->registers[p].kind != kind)
                continue;
            /* Pass 0 tries only callee-saved holders (for values
             * live across a call); pass 1 the rest. With no
             * preference the single pass keeps pool order. */
            if (prefer_callee && pass == 0 && !pool->registers[p].callee_saved)
                continue;
            if (prefer_callee && pass == 1 && pool->registers[p].callee_saved)
                continue;
            int used = 0;
            if (!(phys_active_count && phys_active_count[p] == 0))
            for (size_t a = 0; a < active_count; a++){
                const Interval *other = &intervals[active[a]];
                if (other->physical_index != (int)p)
                    continue;
                if (group_parent && dsu_find((int *)group_parent, (int)active[a]) == dsu_find((int *)group_parent, current_index))
                    continue;
                if (intervals_overlap(other, current)){
                    used = 1;
                    break;
                }
            }
            if (!used && !phys_list_conflicts_with_graph(graph, intervals, phys_head, (int)p, current, -1))
                return (int)p;
        }
        if (!prefer_callee)
            break;
    }
    return -1;
}
static MirAllocStatus take_spill_slot(int **free_slots, size_t *free_count, size_t *free_capacity, int *next_spill, int *slot_out){
    (void)free_slots;
    (void)free_capacity;
    if (*free_count){
        size_t best = 0;
        for (size_t i = 1; i < *free_count; i++){
            if ((*free_slots)[i] < (*free_slots)[best])
                best = i;
        }
        *slot_out = (*free_slots)[best];
        (*free_slots)[best] = (*free_slots)[*free_count - 1];
        (*free_count)--;
        return MIR_ALLOC_OK;
    }
    if (*next_spill == INT_MAX)
        return MIR_ALLOC_OUT_OF_MEMORY;
    *slot_out = *next_spill;
    (*next_spill)++;
    return MIR_ALLOC_OK;
}
static MirAllocStatus push_free_slot(int **free_slots, size_t *free_count, size_t *free_capacity, int slot){
    if (*free_count == *free_capacity){
        size_t next_capacity = *free_capacity ? *free_capacity * 2 : 16;
        if (next_capacity < *free_capacity || next_capacity > SIZE_MAX / sizeof(**free_slots))
            return MIR_ALLOC_OUT_OF_MEMORY;
        int *next = realloc(*free_slots, next_capacity * sizeof(**free_slots));
        if (!next)
            return MIR_ALLOC_OUT_OF_MEMORY;
        *free_slots = next;
        *free_capacity = next_capacity;
    }
    (*free_slots)[(*free_count)++] = slot;
    return MIR_ALLOC_OK;
}
static int compare_ints_alloc(const void *a, const void *b){
    int left = *(const int *)a;
    int right = *(const int *)b;
    return (left > right) - (left < right);
}
typedef struct {
    size_t *items;
    size_t count;
    size_t capacity;
} IntervalHeap;
static int interval_heap_push(IntervalHeap *heap, const Interval *intervals, int value){
    if (heap->count == heap->capacity){
        size_t next = heap->capacity ? heap->capacity * 2 : 64;
        size_t *grown = realloc(heap->items, next * sizeof(*grown));
        if (!grown)
            return 0;
        heap->items = grown;
        heap->capacity = next;
    }
    size_t i = heap->count++;
    heap->items[i] = (size_t)value;
    while (i > 0){
        size_t parent = (i - 1) / 2;
        if (intervals[heap->items[parent]].end <= intervals[heap->items[i]].end)
            break;
        size_t tmp = heap->items[parent];
        heap->items[parent] = heap->items[i];
        heap->items[i] = tmp;
        i = parent;
    }
    return 1;
}
static int interval_heap_pop(IntervalHeap *heap, const Interval *intervals){
    if (!heap->count)
        return -1;
    int top = (int)heap->items[0];
    heap->count--;
    if (heap->count){
        heap->items[0] = heap->items[heap->count];
        size_t i = 0;
        for (;;){
            size_t left = i * 2 + 1;
            size_t right = left + 1;
            size_t smallest = i;
            if (left < heap->count && intervals[heap->items[left]].end < intervals[heap->items[smallest]].end)
                smallest = left;
            if (right < heap->count && intervals[heap->items[right]].end < intervals[heap->items[smallest]].end)
                smallest = right;
            if (smallest == i)
                break;
            size_t tmp = heap->items[i];
            heap->items[i] = heap->items[smallest];
            heap->items[smallest] = tmp;
            i = smallest;
        }
    }
    return top;
}
static MirAllocStatus allocate_function(const MirModule *module, const MirFunction *function, const MirFunctionLiveness *live, const MirFunctionInterference *graph, const MirRegisterPool *pool, MirFunctionAllocation *out){
    memset(out, 0, sizeof(*out));
    out->function_id = function->id;
    size_t count = live->register_count;
    if (!count)
        return MIR_ALLOC_OK;
    if (count > SIZE_MAX / sizeof(Interval) || count > SIZE_MAX / sizeof(int))
        return MIR_ALLOC_OUT_OF_MEMORY;
    int *kinds = malloc(count * sizeof(*kinds));
    Interval *intervals = calloc(count, sizeof(*intervals));
    size_t *active = malloc(count * sizeof(*active));
    SpilledEntry *spilled = malloc(count * sizeof(*spilled));
    int *free_slots = NULL;
    int *group_parent = NULL;
    int *phys_head = NULL;
    size_t *phys_active_count = NULL;
    unsigned char *in_active = NULL;
    size_t free_count = 0;
    size_t free_capacity = 0;
    MirAllocStatus status = MIR_ALLOC_OK;
    if (!kinds || !intervals || !active || !spilled)
        status = MIR_ALLOC_OUT_OF_MEMORY;
    if (status == MIR_ALLOC_OK){
        in_active = calloc(count, sizeof(*in_active));
        if (!in_active)
            status = MIR_ALLOC_OUT_OF_MEMORY;
    }
    if (status == MIR_ALLOC_OK && pool->register_count){
        phys_head = malloc(pool->register_count * sizeof(*phys_head));
        phys_active_count = calloc(pool->register_count, sizeof(*phys_active_count));
        if (!phys_head || !phys_active_count)
            status = MIR_ALLOC_OUT_OF_MEMORY;
        else {
            for (size_t pi = 0; pi < pool->register_count; pi++)
                phys_head[pi] = -1;
        }
    }
    if (status == MIR_ALLOC_OK)
        status = compute_kinds(module, function, live, kinds);
    DefSpans def_spans;
    memset(&def_spans, 0, sizeof(def_spans));
    if (status == MIR_ALLOC_OK)
        status = build_def_spans(function, live, &def_spans);
    for (size_t i = 0; i < count && status == MIR_ALLOC_OK; i++){
        intervals[i].column = (int)i;
        intervals[i].vreg = live->registers[i].vreg;
        intervals[i].kind = kinds[i];
        compute_hull(&live->registers[i], (int)i, &def_spans, &intervals[i].start, &intervals[i].end);
        intervals[i].segments = live->registers[i].segments;
        intervals[i].segment_count = live->registers[i].segment_count;
        intervals[i].physical_index = -1;
        intervals[i].spill_slot = -1;
        intervals[i].next_on_phys = -1;
        intervals[i].crosses_call = 0;
    }
    /* Use lists per interval (by column) for next-use spill
     * selection. Positions are instruction indexes in scan order. */
    size_t *all_uses = NULL;
    if (status == MIR_ALLOC_OK && count){
        size_t *use_counts = calloc(count, sizeof(*use_counts));
        size_t *use_offsets = malloc((count + 1) * sizeof(*use_offsets));
        size_t *use_cursor = malloc(count * sizeof(*use_cursor));
        if (!use_counts || !use_offsets || !use_cursor){
            free(use_counts);
            free(use_offsets);
            free(use_cursor);
            status = MIR_ALLOC_OUT_OF_MEMORY;
        } else {
            for (size_t b = 0; b < function->block_count; b++){
                const MirBasicBlock *block = &function->blocks[b];
                for (size_t i = 0; i < block->instruction_count; i++){
                    const MirInstruction *instruction = &block->instructions[i];
                    size_t position = block->start_index + i;
                    int srcs[2] = {instruction->source1, instruction->source2};
                    for (int o = 0; o < 2; o++){
                        int col = srcs[o] >= 0 ? live_column(live, srcs[o]) : -1;
                        if (col >= 0)
                            use_counts[col]++;
                    }
                    for (size_t a = 0; a < instruction->argument_count; a++){
                        int col = live_column(live, instruction->arguments[a]);
                        if (col >= 0)
                            use_counts[col]++;
                    }
                }
            }
            use_offsets[0] = 0;
            for (size_t i = 0; i < count; i++)
                use_offsets[i + 1] = use_offsets[i] + use_counts[i];
            all_uses = malloc((use_offsets[count] ? use_offsets[count] : 1) * sizeof(*all_uses));
            if (!all_uses){
                free(use_counts);
                free(use_offsets);
                free(use_cursor);
                status = MIR_ALLOC_OUT_OF_MEMORY;
            } else {
                for (size_t i = 0; i < count; i++)
                    use_cursor[i] = use_offsets[i];
                for (size_t b = 0; b < function->block_count; b++){
                    const MirBasicBlock *block = &function->blocks[b];
                    for (size_t i = 0; i < block->instruction_count; i++){
                        const MirInstruction *instruction = &block->instructions[i];
                        size_t position = block->start_index + i;
                        int srcs[2] = {instruction->source1, instruction->source2};
                        for (int o = 0; o < 2; o++){
                            int col = srcs[o] >= 0 ? live_column(live, srcs[o]) : -1;
                            if (col >= 0)
                                all_uses[use_cursor[col]++] = position;
                        }
                        for (size_t a = 0; a < instruction->argument_count; a++){
                            int col = live_column(live, instruction->arguments[a]);
                            if (col >= 0)
                                all_uses[use_cursor[col]++] = position;
                        }
                    }
                }
                for (size_t i = 0; i < count; i++){
                    intervals[i].uses = all_uses + use_offsets[i];
                    intervals[i].use_count = use_counts[i];
                }
                free(use_counts);
                free(use_offsets);
                free(use_cursor);
            }
        }
    }
    /* (crosses_call is computed after sorting below, from exact
     * per-instruction liveness: a value crosses a call iff it is
     * in live_after of that call. Segment-containment overmarks
     * call arguments, which are used by the call but dead after
     * it and need no preservation.) */
    if (status == MIR_ALLOC_OK && count > 1)
        qsort(intervals, count, sizeof(*intervals), compare_intervals);
    if (status == MIR_ALLOC_OK && count){
        int *by_column = malloc(count * sizeof(*by_column));
        if (!by_column)
            status = MIR_ALLOC_OUT_OF_MEMORY;
        else {
            for (size_t i = 0; i < count; i++)
                by_column[intervals[i].column] = (int)i;
            for (size_t b = 0; b < function->block_count; b++){
                const MirBasicBlock *block = &function->blocks[b];
                if (b >= live->block_count)
                    break;
                for (size_t i = 0; i < block->instruction_count; i++){
                    const MirInstruction *call = &block->instructions[i];
                    if (call->op != MIR_CALL && call->op != MIR_INDIRECT_CALL)
                        continue;
                    if (i >= live->blocks[b].instruction_count)
                        continue;
                    const MirRegisterSet *after = &live->blocks[b].instructions[i].live_after;
                    for (size_t r = 0; r < after->register_count; r++){
                        int vreg = after->registers[r];
                        if (vreg == call->destination)
                            continue;
                        int column = live_column(live, vreg);
                        if (column >= 0)
                            intervals[by_column[column]].crosses_call = 1;
                    }
                }
            }
            free(by_column);
        }
    }
    double profile_t0 = mir_profile_now();
    if (mir_profile_enabled()) fprintf(stderr, "mir_alloc build ms=%.3f vregs=%zu\n", profile_t0 * 1e3, count);
    if (status == MIR_ALLOC_OK && graph && graph->move_count){
        group_parent = malloc(count * sizeof(*group_parent));
        int *group_head = malloc(count * sizeof(*group_head));
        int *group_tail = malloc(count * sizeof(*group_tail));
        int *group_next = malloc(count * sizeof(*group_next));
        int max_vreg = -1;
        for (size_t i = 0; i < count; i++){
            if (intervals[i].vreg > max_vreg)
                max_vreg = intervals[i].vreg;
        }
        int *index_by_vreg = max_vreg >= 0 ? malloc(((size_t)max_vreg + 1) * sizeof(*index_by_vreg)) : NULL;
        size_t total_instructions = 0;
        for (size_t b = 0; b < function->block_count; b++)
            total_instructions += function->blocks[b].instruction_count;
        const MirInstruction **by_position = malloc((total_instructions ? total_instructions : 1) * sizeof(*by_position));
        if (!group_parent || !group_head || !group_tail || !group_next || !index_by_vreg || !by_position){
            free(group_head);
            free(group_tail);
            free(group_next);
            free(index_by_vreg);
            free(by_position);
            status = MIR_ALLOC_OUT_OF_MEMORY;
        } else {
            for (size_t i = 0; i < count; i++){
                group_parent[i] = (int)i;
                group_head[i] = (int)i;
                group_tail[i] = (int)i;
                group_next[i] = -1;
            }
            for (int v = 0; v <= max_vreg; v++)
                index_by_vreg[v] = -1;
            for (size_t i = 0; i < count; i++)
                index_by_vreg[intervals[i].vreg] = (int)i;
            for (size_t b = 0; b < function->block_count; b++){
                const MirBasicBlock *block = &function->blocks[b];
                for (size_t i = 0; i < block->instruction_count; i++)
                    by_position[block->start_index + i] = &block->instructions[i];
            }
            for (size_t m = 0; m < graph->move_count; m++){
                int dest_vreg = graph->moves[m].destination;
                int source_vreg = graph->moves[m].source;
                if (dest_vreg < 0 || dest_vreg > max_vreg || source_vreg < 0 || source_vreg > max_vreg)
                    continue;
                int dest = index_by_vreg[dest_vreg];
                int source = index_by_vreg[source_vreg];
                if (dest < 0 || source < 0 || intervals[dest].kind != intervals[source].kind)
                    continue;
                int dest_root = dsu_find(group_parent, dest);
                int source_root = dsu_find(group_parent, source);
                if (dest_root == source_root)
                    continue;
                int mergeable = 1;
                for (int x = group_head[dest_root]; x >= 0 && mergeable; x = group_next[x]){
                    for (int y = group_head[source_root]; y >= 0; y = group_next[y]){
                        if (mir_interference_has_edge(graph, intervals[x].vreg, intervals[y].vreg) == 1 ||
                            !pair_touch_safe(by_position, total_instructions, &intervals[x], &intervals[y]))
                            mergeable = 0;
                    }
                }
                if (mergeable){
                    group_parent[dest_root] = source_root;
                    group_next[group_tail[source_root]] = group_head[dest_root];
                    group_tail[source_root] = group_tail[dest_root];
                }
            }
        }
        free(group_head);
        free(group_tail);
        free(group_next);
        free(index_by_vreg);
        free(by_position);
    }
    if (mir_profile_enabled()) fprintf(stderr, "mir_alloc groups ms=%.3f\n", (mir_profile_now() - profile_t0) * 1e3);
    /* Indexes for the affinity searches below: vreg -> interval,
     * moves grouped by source (the graph list is already grouped
     * by destination), and DSU group members in interval order.
     * These replace per-interval scans of all moves/intervals with
     * binary searches and group-sized scans, visiting candidates
     * in the same order the linear scans did. */
    VregIndex *vreg_index = NULL;
    MirMovePreference *moves_by_source = NULL;
    size_t *group_member_start = NULL;
    int *group_members = NULL;
    if (status == MIR_ALLOC_OK && count){
        vreg_index = malloc(count * sizeof(*vreg_index));
        if (!vreg_index)
            status = MIR_ALLOC_OUT_OF_MEMORY;
        else {
            for (size_t i = 0; i < count; i++){
                vreg_index[i].vreg = intervals[i].vreg;
                vreg_index[i].index = (int)i;
            }
            qsort(vreg_index, count, sizeof(*vreg_index), compare_vreg_index);
        }
    }
    if (status == MIR_ALLOC_OK && graph && graph->move_count){
        moves_by_source = malloc(graph->move_count * sizeof(*moves_by_source));
        if (!moves_by_source)
            status = MIR_ALLOC_OUT_OF_MEMORY;
        else {
            memcpy(moves_by_source, graph->moves, graph->move_count * sizeof(*moves_by_source));
            qsort(moves_by_source, graph->move_count, sizeof(*moves_by_source), compare_moves_by_source);
        }
    }
    if (status == MIR_ALLOC_OK && group_parent){
        group_member_start = calloc(count + 1, sizeof(*group_member_start));
        group_members = malloc(count * sizeof(*group_members));
        int *group_cursor = count ? malloc(count * sizeof(*group_cursor)) : NULL;
        if (!group_member_start || !group_members || (count && !group_cursor)){
            free(group_cursor);
            status = MIR_ALLOC_OUT_OF_MEMORY;
        } else {
            for (size_t i = 0; i < count; i++)
                group_member_start[dsu_find(group_parent, (int)i) + 1]++;
            for (size_t i = 0; i < count; i++)
                group_member_start[i + 1] += group_member_start[i];
            for (size_t i = 0; i < count; i++)
                group_cursor[i] = (int)group_member_start[i];
            for (size_t i = 0; i < count; i++){
                int root = dsu_find(group_parent, (int)i);
                group_members[group_cursor[root]++] = (int)i;
            }
            free(group_cursor);
        }
    }
    int pool_has_callee = 0;
    for (size_t pi = 0; pi < pool->register_count; pi++)
        if (pool->registers[pi].callee_saved)
            pool_has_callee = 1;
    double profile_t1 = mir_profile_now();
    IntervalHeap expiry_heap;
    memset(&expiry_heap, 0, sizeof(expiry_heap));
    size_t active_count = 0;
    size_t spilled_count = 0;
    int next_spill = 0;
    for (size_t idx = 0; idx < count && status == MIR_ALLOC_OK; idx++){
        Interval *current = &intervals[idx];
        while (expiry_heap.count){
            int top_idx = (int)expiry_heap.items[0];
            if (intervals[top_idx].end > current->start)
                break;
            interval_heap_pop(&expiry_heap, intervals);
            if (in_active && in_active[top_idx]){
                in_active[top_idx] = 0;
                if (phys_active_count && intervals[top_idx].physical_index >= 0)
                    phys_active_count[intervals[top_idx].physical_index]--;
            }
        }
        {
            size_t kept = 0;
            for (size_t a = 0; a < active_count; a++){
                size_t candidate_idx = active[a];
                if (in_active && in_active[candidate_idx])
                    active[kept++] = candidate_idx;
            }
            active_count = kept;
        }
        for (size_t s = 0; s < spilled_count;){
            if (spilled[s].end <= current->start){
                int slot = spilled[s].slot;
                spilled[s] = spilled[spilled_count - 1];
                spilled_count--;
                status = push_free_slot(&free_slots, &free_count, &free_capacity, slot);
                if (status != MIR_ALLOC_OK)
                    break;
            } else {
                s++;
            }
        }
        if (status != MIR_ALLOC_OK)
            break;
        int physical = -1;
        if (graph && vreg_index){
            size_t lo = 0;
            size_t hi = graph->move_count;
            while (lo < hi){
                size_t mid = lo + (hi - lo) / 2;
                if (graph->moves[mid].destination < current->vreg)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            for (size_t m = lo; m < graph->move_count && physical < 0 && graph->moves[m].destination == current->vreg; m++){
                int iv = vreg_index_lookup(vreg_index, count, graph->moves[m].source);
                if (iv < 0 || intervals[iv].physical_index < 0)
                    continue;
                int candidate = intervals[iv].physical_index;
                if ((int)pool->registers[candidate].kind != pool_kind_for(current->kind))
                    continue;
                int in_use = 0;
                for (size_t a = 0; a < active_count; a++){
                    if (intervals[active[a]].physical_index == candidate &&
                        intervals[active[a]].vreg != graph->moves[m].source &&
                        intervals_overlap(&intervals[active[a]], current))
                        in_use = 1;
                }
                if (!in_use && !phys_list_conflicts_with_graph(graph, intervals, phys_head, candidate, current, -1) &&
                    !(current->crosses_call && pool_has_callee && !pool->registers[candidate].callee_saved))
                    physical = candidate;
            }
        }
        if (graph){
            /* Reverse affinity: this interval is the source of a
             * move whose destination was allocated earlier (the
             * phi-elimination commit copies). Coalescing into the
             * destination register removes the copy when the
             * segments are disjoint; the graph check below still
             * applies. */
            if (moves_by_source && vreg_index){
                size_t lo = 0;
                size_t hi = graph->move_count;
                while (lo < hi){
                    size_t mid = lo + (hi - lo) / 2;
                    if (moves_by_source[mid].source < current->vreg)
                        lo = mid + 1;
                    else
                        hi = mid;
                }
                for (size_t m = lo; m < graph->move_count && physical < 0 && moves_by_source[m].source == current->vreg; m++){
                    int iv = vreg_index_lookup(vreg_index, count, moves_by_source[m].destination);
                    if (iv < 0 || intervals[iv].physical_index < 0)
                        continue;
                    int candidate = intervals[iv].physical_index;
                    if ((int)pool->registers[candidate].kind != pool_kind_for(current->kind))
                        continue;
                    int in_use = 0;
                    for (size_t a = 0; a < active_count; a++){
                        if (intervals[active[a]].physical_index == candidate &&
                            intervals[active[a]].vreg != moves_by_source[m].destination &&
                            intervals_overlap(&intervals[active[a]], current))
                            in_use = 1;
                    }
                    if (!in_use && !phys_list_conflicts_with_graph(graph, intervals, phys_head, candidate, current, -1) &&
                        !(current->crosses_call && pool_has_callee && !pool->registers[candidate].callee_saved))
                        physical = candidate;
                }
            }
        }
        if (physical < 0 && group_parent && group_member_start){
            int root = dsu_find(group_parent, (int)idx);
            for (size_t gi = group_member_start[root]; gi < group_member_start[root + 1] && physical < 0; gi++){
                size_t iv = (size_t)group_members[gi];
                if ((int)iv == (int)idx || intervals[iv].physical_index < 0)
                    continue;
                int candidate = intervals[iv].physical_index;
                if ((int)pool->registers[candidate].kind != pool_kind_for(current->kind))
                    continue;
                int in_use = 0;
                for (size_t a = 0; a < active_count; a++){
                    if (intervals[active[a]].physical_index == candidate &&
                        dsu_find(group_parent, (int)active[a]) != root &&
                        intervals_overlap(&intervals[active[a]], current))
                        in_use = 1;
                }
                if (!in_use && !phys_list_conflicts_with_graph(graph, intervals, phys_head, candidate, current, -1) &&
                    !(current->crosses_call && pool_has_callee && !pool->registers[candidate].callee_saved))
                    physical = candidate;
            }
        }
        if (physical < 0)
            physical = find_free_physical(pool, intervals, active, active_count, current->kind, current, group_parent, (int)idx, graph, phys_head, phys_active_count, current->crosses_call);
        if (physical >= 0 && phys_list_conflicts_with_graph(graph, intervals, phys_head, physical, current, -1))
            physical = -1;
        if (physical >= 0){
            current->physical_index = physical;
            if (phys_active_count)
                phys_active_count[physical]++;
            if (phys_head){
                current->next_on_phys = phys_head[physical];
                phys_head[physical] = (int)idx;
            }
            active[active_count++] = idx;
            if (in_active)
                in_active[idx] = 1;
            if (!interval_heap_push(&expiry_heap, intervals, (int)idx)){
                status = MIR_ALLOC_OUT_OF_MEMORY;
                break;
            }
            continue;
        }
        /* Spill victim choice by remaining-use count (then
         * farthest end): values used rarely from here on are
         * cheapest to reload. Farthest-end alone punishes
         * long-lived but frequently used values such as promoted
         * pointer parameters. */
        size_t candidate = SIZE_MAX;
        size_t candidate_end = 0;
        int candidate_vreg = INT_MIN;
        size_t candidate_remaining = 0;
        size_t current_remaining = interval_remaining_uses(current, current->start);
        for (size_t a = 0; a < active_count; a++){
            Interval *other = &intervals[active[a]];
            if (other->kind != current->kind)
                continue;
            size_t remaining = interval_remaining_uses(other, current->start);
            if (candidate == SIZE_MAX || remaining < candidate_remaining ||
                (remaining == candidate_remaining && other->end > candidate_end) ||
                (remaining == candidate_remaining && other->end == candidate_end && other->vreg > candidate_vreg)){
                candidate = active[a];
                candidate_end = other->end;
                candidate_vreg = other->vreg;
                candidate_remaining = remaining;
            }
        }
        int slot = -1;
        int steal_blocked = 0;
        if (candidate != SIZE_MAX){
            for (size_t a = 0; a < active_count; a++){
                if (active[a] == candidate)
                    continue;
                if (intervals[active[a]].physical_index == intervals[candidate].physical_index &&
                    !(group_parent && dsu_find(group_parent, (int)active[a]) == dsu_find(group_parent, (int)idx)) &&
                    intervals_overlap(&intervals[active[a]], current))
                    steal_blocked = 1;
            }
        }
        int steal_victim = candidate != SIZE_MAX &&
            (candidate_remaining < current_remaining ||
             (candidate_remaining == current_remaining && candidate_end > current->end)) && !steal_blocked &&
            !phys_list_conflicts_with_graph(graph, intervals, phys_head, intervals[candidate].physical_index, current, (int)candidate);
        if (steal_victim){
            /* A victim's hull starts in the past, so it may overlap
             * the previous holder of a recycled slot; victims
             * always take a fresh slot. */
            if (next_spill == INT_MAX){
                status = MIR_ALLOC_OUT_OF_MEMORY;
                break;
            }
            slot = next_spill++;
        } else {
            status = take_spill_slot(&free_slots, &free_count, &free_capacity, &next_spill, &slot);
            if (status != MIR_ALLOC_OK)
                break;
        }
        if (steal_victim){
            Interval *victim = &intervals[candidate];
            current->physical_index = victim->physical_index;
            if (phys_active_count)
                phys_active_count[current->physical_index]++;
            if (phys_head){
                current->next_on_phys = phys_head[current->physical_index];
                phys_head[current->physical_index] = (int)idx;
            }
            if (phys_active_count)
                phys_active_count[current->physical_index]--;
            if (in_active)
                in_active[candidate] = 0;
            victim->physical_index = -1;
            victim->spill_slot = slot;
            spilled[spilled_count].end = victim->end;
            spilled[spilled_count].slot = slot;
            spilled_count++;
            for (size_t a = 0; a < active_count; a++){
                if (active[a] == candidate){
                    active[a] = active[active_count - 1];
                    active_count--;
                    break;
                }
            }
            active[active_count++] = idx;
            if (in_active)
                in_active[idx] = 1;
            if (!interval_heap_push(&expiry_heap, intervals, (int)idx))
                status = MIR_ALLOC_OUT_OF_MEMORY;
        } else {
            current->spill_slot = slot;
            spilled[spilled_count].end = current->end;
            spilled[spilled_count].slot = slot;
            spilled_count++;
        }
    }
    if (mir_profile_enabled()) fprintf(stderr, "mir_alloc assign ms=%.3f spills=%d\n", (mir_profile_now() - profile_t1) * 1e3, next_spill);
    if (status == MIR_ALLOC_OK){
        if (count > SIZE_MAX / sizeof(*out->assignments) ||
            (count && ! intervals)){
            status = MIR_ALLOC_OUT_OF_MEMORY;
        } else if (count){
            out->assignments = calloc(count, sizeof(*out->assignments));
            if (!out->assignments)
                status = MIR_ALLOC_OUT_OF_MEMORY;
        }
    }
    if (status == MIR_ALLOC_OK){
        out->assignment_count = count;
        out->spill_slot_count = (size_t)next_spill;
        for (size_t i = 0; i < count; i++){
            Interval *interval = &intervals[i];
            MirVRegAssignment *assignment = &out->assignments[i];
            assignment->vreg = interval->vreg;
            assignment->kind = (MirValueKind)interval->kind;
            if (interval->physical_index >= 0){
                assignment->location = MIR_LOCATION_REGISTER;
                assignment->physical_register = pool->registers[interval->physical_index].id;
                assignment->spill_slot = -1;
            } else {
                assignment->location = MIR_LOCATION_SPILL;
                assignment->physical_register = -1;
                assignment->spill_slot = interval->spill_slot;
                out->spilled_register_count++;
            }
        }
        if (count > 1)
            qsort(out->assignments, count, sizeof(*out->assignments), compare_assignments);
    }
    free(kinds);
    free(vreg_index);
    free(moves_by_source);
    free(group_member_start);
    free(group_members);
    free(all_uses);
    def_spans_free(&def_spans);
    free(group_parent);
    free(phys_head);
    free(phys_active_count);
    free(in_active);
    free(expiry_heap.items);
    free(intervals);
    free(active);
    free(spilled);
    free(free_slots);
    return status;
}
static MirAllocStatus mir_allocate_impl(const MirModule *module, const MirRegisterPool *pool, const MirLiveness *live, const MirInterference *graph, MirAllocation **out_allocation){
    MirAllocStatus status = MIR_ALLOC_OK;
    MirAllocation *result = calloc(1, sizeof(*result));
    if (!result)
        return MIR_ALLOC_OUT_OF_MEMORY;
    if (module->function_count){
        result->functions = calloc(module->function_count, sizeof(*result->functions));
        if (!result->functions){
            free(result);
            return MIR_ALLOC_OUT_OF_MEMORY;
        }
        result->function_count = module->function_count;
    }
    for (size_t i = 0; i < module->function_count && status == MIR_ALLOC_OK; i++)
        status = allocate_function(module, &module->functions[i], &live->functions[i], &graph->functions[i], pool, &result->functions[i]);
    if (status != MIR_ALLOC_OK){
        mir_allocation_free(result);
        return status;
    }
    *out_allocation = result;
    return MIR_ALLOC_OK;
}
MirAllocStatus mir_allocate_with_analyses(const MirModule *module, const MirRegisterPool *pool, const MirLiveness *live, const MirInterference *graph, MirAllocation **out_allocation){
    if (out_allocation)
        *out_allocation = NULL;
    if (!module || !out_allocation || !live || !graph)
        return MIR_ALLOC_INVALID_MODULE;
    if (live->function_count != module->function_count || graph->function_count != module->function_count)
        return MIR_ALLOC_INVALID_MODULE;
    MirAllocStatus status = validate_pool(pool);
    if (status != MIR_ALLOC_OK)
        return status;
    return mir_allocate_impl(module, pool, live, graph, out_allocation);
}
MirAllocStatus mir_allocate(const MirModule *module, const MirRegisterPool *pool, MirAllocation **out_allocation){
    if (out_allocation)
        *out_allocation = NULL;
    if (!module || !out_allocation)
        return MIR_ALLOC_INVALID_MODULE;
    MirAllocStatus status = validate_pool(pool);
    if (status != MIR_ALLOC_OK)
        return status;
    MirLiveness *live = NULL;
    MirLivenessStatus live_status = mir_liveness_analyze(module, &live);
    if (live_status == MIR_LIVENESS_OUT_OF_MEMORY)
        return MIR_ALLOC_OUT_OF_MEMORY;
    if (live_status == MIR_LIVENESS_INVALID_MODULE)
        return MIR_ALLOC_INVALID_MODULE;
    if (live_status != MIR_LIVENESS_OK)
        return MIR_ALLOC_INVALID_MIR;
    MirInterference *graph = NULL;
    MirInterferenceStatus graph_status = mir_interference_build_with_live(module, live, &graph);
    if (graph_status == MIR_INTERFERE_OUT_OF_MEMORY){
        mir_liveness_free(live);
        return MIR_ALLOC_OUT_OF_MEMORY;
    }
    if (graph_status != MIR_INTERFERE_OK){
        mir_liveness_free(live);
        return MIR_ALLOC_INVALID_MIR;
    }
    status = mir_allocate_impl(module, pool, live, graph, out_allocation);
    mir_interference_free(graph);
    mir_liveness_free(live);
    return status;
}
static int is_move_pair(const MirFunctionInterference *graph, int left, int right){
    if (!graph)
        return 0;
    for (size_t i = 0; i < graph->move_count; i++){
        if ((graph->moves[i].destination == left && graph->moves[i].source == right) ||
            (graph->moves[i].destination == right && graph->moves[i].source == left))
            return 1;
    }
    return 0;
}
static int move_connected_dsu(const int *parent, int parent_size, int left, int right){
    if (!parent || left < 0 || right < 0 || left >= parent_size || right >= parent_size)
        return 0;
    return dsu_find((int *)parent, left) == dsu_find((int *)parent, right);
}
static const MirVRegAssignment *val_sort_assignments;
static int compare_assignment_holders(const void *a, const void *b){
    const MirVRegAssignment *left = &val_sort_assignments[*(const int *)a];
    const MirVRegAssignment *right = &val_sort_assignments[*(const int *)b];
    if (left->location != right->location)
        return left->location < right->location ? -1 : 1;
    int left_holder = left->location == MIR_LOCATION_REGISTER ? left->physical_register : left->spill_slot;
    int right_holder = right->location == MIR_LOCATION_REGISTER ? right->physical_register : right->spill_slot;
    if (left_holder != right_holder)
        return left_holder < right_holder ? -1 : 1;
    return 0;
}
typedef struct {
    size_t start;
    size_t end;
    size_t member;
} SweepEntry;
static int compare_sweep_entries(const void *a, const void *b){
    const SweepEntry *left = a;
    const SweepEntry *right = b;
    if (left->start != right->start)
        return left->start < right->start ? -1 : 1;
    if (left->end != right->end)
        return left->end < right->end ? -1 : 1;
    if (left->member != right->member)
        return left->member < right->member ? -1 : 1;
    return 0;
}
static MirAllocStatus mir_allocation_validate_with_analyses(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, const MirLiveness *live, const MirInterference *graph){
    MirAllocStatus status = MIR_ALLOC_OK;
    for (size_t f = 0; f < module->function_count && status == MIR_ALLOC_OK; f++){
        const MirFunction *function = &module->functions[f];
        const MirFunctionAllocation *fn_alloc = &allocation->functions[f];
        const MirFunctionLiveness *fn_live = &live->functions[f];
        const MirFunctionInterference *fn_graph = &graph->functions[f];
        int *move_parent = NULL;
        int move_parent_size = 0;
        if (fn_graph->move_count){
            int max_vreg = -1;
            for (size_t r = 0; r < fn_live->register_count; r++){
                if (fn_live->registers[r].vreg > max_vreg)
                    max_vreg = fn_live->registers[r].vreg;
            }
            if (max_vreg >= 0){
                move_parent_size = max_vreg + 1;
                move_parent = malloc((size_t)move_parent_size * sizeof(*move_parent));
                if (move_parent){
                    for (int v = 0; v < move_parent_size; v++)
                        move_parent[v] = v;
                    for (size_t m = 0; m < fn_graph->move_count; m++){
                        int dest = fn_graph->moves[m].destination;
                        int source = fn_graph->moves[m].source;
                        if (dest >= 0 && dest < move_parent_size && source >= 0 && source < move_parent_size){
                            int dest_root = dsu_find(move_parent, dest);
                            int source_root = dsu_find(move_parent, source);
                            if (dest_root != source_root)
                                move_parent[dest_root] = source_root;
                        }
                    }
                }
            }
        }
        if (fn_alloc->function_id != function->id){
            free(move_parent);
            status = MIR_ALLOC_INVALID_ALLOCATION;
            break;
        }
        if (fn_live->register_count > SIZE_MAX / sizeof(int)){
            free(move_parent);
            status = MIR_ALLOC_OUT_OF_MEMORY;
            break;
        }
        int *kinds = fn_live->register_count ? malloc(fn_live->register_count * sizeof(*kinds)) : NULL;
        size_t *starts = fn_live->register_count ? malloc(fn_live->register_count * sizeof(*starts)) : NULL;
        size_t *ends = fn_live->register_count ? malloc(fn_live->register_count * sizeof(*ends)) : NULL;
        if ((fn_live->register_count && (!kinds || !starts || !ends))){
            free(kinds);
            free(starts);
            free(ends);
            free(move_parent);
            status = MIR_ALLOC_OUT_OF_MEMORY;
            break;
        }
        DefSpans fn_spans;
        memset(&fn_spans, 0, sizeof(fn_spans));
        int *sorted_vregs = NULL;
        if (fn_live->register_count)
            status = compute_kinds(module, function, fn_live, kinds);
        if (status == MIR_ALLOC_OK)
            status = build_def_spans(function, fn_live, &fn_spans);
        for (size_t r = 0; r < fn_live->register_count && status == MIR_ALLOC_OK; r++)
            compute_hull(&fn_live->registers[r], (int)r, &fn_spans, &starts[r], &ends[r]);
        if (status == MIR_ALLOC_OK && fn_alloc->assignment_count){
            sorted_vregs = malloc(fn_alloc->assignment_count * sizeof(*sorted_vregs));
            if (!sorted_vregs)
                status = MIR_ALLOC_OUT_OF_MEMORY;
            else {
                for (size_t a = 0; a < fn_alloc->assignment_count; a++)
                    sorted_vregs[a] = fn_alloc->assignments[a].vreg;
                if (fn_alloc->assignment_count > 1)
                    qsort(sorted_vregs, fn_alloc->assignment_count, sizeof(*sorted_vregs), compare_ints_alloc);
            }
        }
        for (size_t r = 0; r < fn_live->register_count && status == MIR_ALLOC_OK; r++){
            int vreg = fn_live->registers[r].vreg;
            size_t lo = 0;
            size_t hi = fn_alloc->assignment_count;
            while (lo < hi){
                size_t mid = lo + (hi - lo) / 2;
                if (sorted_vregs[mid] < vreg)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            size_t occurrences = 0;
            while (lo + occurrences < fn_alloc->assignment_count && sorted_vregs[lo + occurrences] == vreg)
                occurrences++;
            if (occurrences > 1)
                status = MIR_ALLOC_INVALID_ALLOCATION;
            else if (fn_live->registers[r].has_definition && !occurrences)
                status = MIR_ALLOC_INVALID_ALLOCATION;
        }
        free(sorted_vregs);
        def_spans_free(&fn_spans);
        for (size_t a = 0; a < fn_alloc->assignment_count && status == MIR_ALLOC_OK; a++){
            const MirVRegAssignment *assignment = &fn_alloc->assignments[a];
            int column = live_column(fn_live, assignment->vreg);
            if (column < 0){
                status = MIR_ALLOC_INVALID_ALLOCATION;
                break;
            }
            if ((int)assignment->kind != kinds[column]){
                status = MIR_ALLOC_INVALID_ALLOCATION;
                break;
            }
            if (assignment->location == MIR_LOCATION_REGISTER){
                int pool_index = -1;
                for (size_t p = 0; p < pool->register_count; p++){
                    if (pool->registers[p].id == assignment->physical_register)
                        pool_index = (int)p;
                }
                if (pool_index < 0 || (int)pool->registers[pool_index].kind != pool_kind_for((int)assignment->kind) || assignment->spill_slot != -1)
                    status = MIR_ALLOC_INVALID_ALLOCATION;
            } else if (assignment->location == MIR_LOCATION_SPILL){
                if (assignment->spill_slot < 0 || assignment->physical_register != -1)
                    status = MIR_ALLOC_INVALID_ALLOCATION;
            } else {
                status = MIR_ALLOC_INVALID_ALLOCATION;
            }
        }
        {
            /* Bucket assignments by holder (register or spill slot)
             * so pair checks only run within same-holder runs. */
            size_t assignment_count = fn_alloc->assignment_count;
            int *order = NULL;
            int *assign_columns = NULL;
            if (assignment_count){
                order = malloc(assignment_count * sizeof(*order));
                assign_columns = malloc(assignment_count * sizeof(*assign_columns));
                if (!order || !assign_columns){
                    free(order);
                    free(assign_columns);
                    free(kinds);
                    free(starts);
                    free(ends);
                    free(move_parent);
                    return MIR_ALLOC_OUT_OF_MEMORY;
                }
                for (size_t i = 0; i < assignment_count; i++){
                    order[i] = (int)i;
                    assign_columns[i] = live_column(fn_live, fn_alloc->assignments[i].vreg);
                }
                val_sort_assignments = fn_alloc->assignments;
                if (assignment_count > 1)
                    qsort(order, assignment_count, sizeof(*order), compare_assignment_holders);
            }
            size_t run_start = 0;
            while (run_start < assignment_count && status == MIR_ALLOC_OK){
                size_t run_end = run_start + 1;
                const MirVRegAssignment *first = &fn_alloc->assignments[order[run_start]];
                while (run_end < assignment_count){
                    const MirVRegAssignment *candidate = &fn_alloc->assignments[order[run_end]];
                    int same = candidate->location == first->location &&
                        (first->location == MIR_LOCATION_REGISTER
                            ? candidate->physical_register == first->physical_register
                            : candidate->spill_slot == first->spill_slot);
                    if (!same)
                        break;
                    run_end++;
                }
                {
                    /* Sweep-line overlap detection within the holder
                     * run. Each member contributes its live segments
                     * (or a single hull range when it has none, which
                     * is exactly the segments_overlap fallback).
                     * Entries sorted by start; expired entries
                     * (end <= current start) can overlap no later
                     * entry, so only active entries are pair-checked.
                     * This still detects every overlapping pair of
                     * distinct members: overlapping ranges are both
                     * active when the later-starting one is swept.
                     * Cost is O(E log E + overlapping segment pairs)
                     * instead of O(members^2) pair scans. */
                    size_t entry_count = 0;
                    for (size_t a = run_start; a < run_end; a++){
                        int column = assign_columns[order[a]];
                        entry_count += fn_live->registers[column].segment_count
                            ? fn_live->registers[column].segment_count : 1;
                    }
                    SweepEntry *entries = malloc((entry_count ? entry_count : 1) * sizeof(*entries));
                    SweepEntry *active_entries = malloc((entry_count ? entry_count : 1) * sizeof(*active_entries));
                    if (!entries || !active_entries){
                        free(entries);
                        free(active_entries);
                        free(order);
                        free(assign_columns);
                        free(kinds);
                        free(starts);
                        free(ends);
                        free(move_parent);
                        return MIR_ALLOC_OUT_OF_MEMORY;
                    }
                    size_t filled = 0;
                    for (size_t a = run_start; a < run_end; a++){
                        int column = assign_columns[order[a]];
                        const MirRegisterLiveness *reg = &fn_live->registers[column];
                        if (reg->segment_count){
                            for (size_t s = 0; s < reg->segment_count; s++){
                                entries[filled].start = reg->segments[s].start;
                                entries[filled].end = reg->segments[s].end;
                                entries[filled].member = a;
                                filled++;
                            }
                        } else {
                            entries[filled].start = starts[column];
                            entries[filled].end = ends[column];
                            entries[filled].member = a;
                            filled++;
                        }
                    }
                    if (filled > 1)
                        qsort(entries, filled, sizeof(*entries), compare_sweep_entries);
                    size_t active_count = 0;
                    for (size_t e = 0; e < filled && status == MIR_ALLOC_OK; e++){
                        size_t kept = 0;
                        for (size_t k = 0; k < active_count; k++){
                            if (active_entries[k].end > entries[e].start)
                                active_entries[kept++] = active_entries[k];
                        }
                        active_count = kept;
                        for (size_t k = 0; k < active_count; k++){
                            if (active_entries[k].member == entries[e].member)
                                continue;
                            if (!ranges_overlap(active_entries[k].start, active_entries[k].end,
                                                entries[e].start, entries[e].end))
                                continue;
                            const MirVRegAssignment *left = &fn_alloc->assignments[order[active_entries[k].member]];
                            const MirVRegAssignment *right = &fn_alloc->assignments[order[entries[e].member]];
                            if (left->location == MIR_LOCATION_REGISTER &&
                                !(move_connected_dsu(move_parent, move_parent_size, left->vreg, right->vreg) || is_move_pair(fn_graph, left->vreg, right->vreg))){
                                /* Move counterparts may share a register even
                                 * though their segments touch at the copy; the
                                 * interference-edge check below still applies. */
                                status = MIR_ALLOC_INVALID_ALLOCATION;
                            }
                            if (left->location == MIR_LOCATION_SPILL){
                                status = MIR_ALLOC_INVALID_ALLOCATION;
                            }
                            if (status != MIR_ALLOC_OK)
                                break;
                        }
                        if (status == MIR_ALLOC_OK)
                            active_entries[active_count++] = entries[e];
                    }
                    free(entries);
                    free(active_entries);
                }
                run_start = run_end;
            }
            free(order);
            free(assign_columns);
        }
        if (status == MIR_ALLOC_OK && fn_graph->node_count){
            int max_vreg = -1;
            for (size_t i = 0; i < fn_alloc->assignment_count; i++){
                if (fn_alloc->assignments[i].vreg > max_vreg)
                    max_vreg = fn_alloc->assignments[i].vreg;
            }
            int *assignment_by_vreg = max_vreg >= 0 ? malloc(((size_t)max_vreg + 1) * sizeof(*assignment_by_vreg)) : NULL;
            if (!assignment_by_vreg && max_vreg >= 0){
                status = MIR_ALLOC_OUT_OF_MEMORY;
            } else if (assignment_by_vreg){
                for (int v = 0; v <= max_vreg; v++)
                    assignment_by_vreg[v] = -1;
                for (size_t i = 0; i < fn_alloc->assignment_count; i++)
                    assignment_by_vreg[fn_alloc->assignments[i].vreg] = (int)i;
                for (size_t n = 0; n < fn_graph->node_count && status == MIR_ALLOC_OK; n++){
                    const MirInterferenceNode *node = &fn_graph->nodes[n];
                    if (node->vreg < 0 || node->vreg > max_vreg || assignment_by_vreg[node->vreg] < 0)
                        continue;
                    const MirVRegAssignment *left = &fn_alloc->assignments[assignment_by_vreg[node->vreg]];
                    if (left->location != MIR_LOCATION_REGISTER)
                        continue;
                    for (size_t nb = 0; nb < node->neighbor_count; nb++){
                        int other = node->neighbors[nb];
                        if (other <= node->vreg || other > max_vreg || assignment_by_vreg[other] < 0)
                            continue;
                        const MirVRegAssignment *right = &fn_alloc->assignments[assignment_by_vreg[other]];
                        if (right->location == MIR_LOCATION_REGISTER && right->physical_register == left->physical_register){
                            status = MIR_ALLOC_INVALID_ALLOCATION;
                            break;
                        }
                    }
                }
                free(assignment_by_vreg);
            }
        }
        free(kinds);
        free(starts);
        free(ends);
        free(move_parent);
    }
    return status;
}
void mir_allocation_free(MirAllocation *allocation){
    if (!allocation)
        return;
    if (allocation->functions){
        for (size_t i = 0; i < allocation->function_count; i++)
            free(allocation->functions[i].assignments);
        free(allocation->functions);
    }
    free(allocation);
}
const char *mir_alloc_status_string(MirAllocStatus status){
    switch (status){
    case MIR_ALLOC_OK: return "ok";
    case MIR_ALLOC_INVALID_MODULE: return "invalid module";
    case MIR_ALLOC_INVALID_POOL: return "invalid pool";
    case MIR_ALLOC_INVALID_MIR: return "invalid MIR";
    case MIR_ALLOC_INVALID_ALLOCATION: return "invalid allocation";
    case MIR_ALLOC_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
MirAllocStatus mir_allocation_validate(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation){
    if (!module)
        return MIR_ALLOC_INVALID_MODULE;
    MirAllocStatus status = validate_pool(pool);
    if (status != MIR_ALLOC_OK)
        return status;
    if (!allocation)
        return MIR_ALLOC_INVALID_ALLOCATION;
    if (allocation->function_count != module->function_count)
        return MIR_ALLOC_INVALID_ALLOCATION;
    MirLiveness *live = NULL;
    MirLivenessStatus live_status = mir_liveness_analyze(module, &live);
    if (live_status == MIR_LIVENESS_OUT_OF_MEMORY)
        return MIR_ALLOC_OUT_OF_MEMORY;
    if (live_status == MIR_LIVENESS_INVALID_MODULE)
        return MIR_ALLOC_INVALID_MODULE;
    if (live_status != MIR_LIVENESS_OK)
        return MIR_ALLOC_INVALID_MIR;
    MirInterference *graph = NULL;
    MirInterferenceStatus graph_status = mir_interference_build_with_live(module, live, &graph);
    if (graph_status == MIR_INTERFERE_OUT_OF_MEMORY){
        mir_liveness_free(live);
        return MIR_ALLOC_OUT_OF_MEMORY;
    }
    if (graph_status != MIR_INTERFERE_OK){
        mir_liveness_free(live);
        return MIR_ALLOC_INVALID_MIR;
    }
    status = mir_allocation_validate_with_analyses(module, pool, allocation, live, graph);
    mir_liveness_free(live);
    mir_interference_free(graph);
    return status;
}
MirAllocStatus mir_allocation_validate_precomputed(const MirModule *module, const MirRegisterPool *pool, const MirAllocation *allocation, const MirLiveness *live, const MirInterference *graph){
    if (!module)
        return MIR_ALLOC_INVALID_MODULE;
    MirAllocStatus status = validate_pool(pool);
    if (status != MIR_ALLOC_OK)
        return status;
    if (!allocation)
        return MIR_ALLOC_INVALID_ALLOCATION;
    if (!live || !graph)
        return MIR_ALLOC_INVALID_MODULE;
    if (allocation->function_count != module->function_count)
        return MIR_ALLOC_INVALID_ALLOCATION;
    return mir_allocation_validate_with_analyses(module, pool, allocation, live, graph);
}
