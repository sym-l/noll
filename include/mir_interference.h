/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef MIR_INTERFERENCE_H
#define MIR_INTERFERENCE_H
#include <stddef.h>
#include "mir.h"
#include "mir_liveness.h"
/*
 * Register interference graph over the virtual registers of a MIR
 * module, built from the liveness analysis. An undirected edge means
 * two registers are simultaneously live and cannot share a physical
 * register. Move preferences (MOV destination/source pairs) are kept
 * separately and never become edges by themselves. Nodes and neighbor
 * lists are sorted, so construction is deterministic. The caller owns
 * the result and releases it with mir_interference_free.
 */
typedef enum {
    MIR_INTERFERE_OK,
    MIR_INTERFERE_INVALID_MODULE,
    MIR_INTERFERE_INVALID_MIR,
    MIR_INTERFERE_OUT_OF_MEMORY
} MirInterferenceStatus;
typedef struct {
    int vreg;
    int *neighbors;
    size_t neighbor_count;
} MirInterferenceNode;
typedef struct {
    int destination;
    int source;
} MirMovePreference;
typedef struct {
    int function_id;
    MirInterferenceNode *nodes;
    size_t node_count;
    size_t edge_count;
    MirMovePreference *moves;
    size_t move_count;
} MirFunctionInterference;
typedef struct {
    MirFunctionInterference *functions;
    size_t function_count;
} MirInterference;
MirInterferenceStatus mir_interference_build(const MirModule *module, MirInterference **out_graph);
/* Same build reusing caller-built liveness (ownership stays
 * with the caller). */
MirInterferenceStatus mir_interference_build_with_live(const MirModule *module, const MirLiveness *live, MirInterference **out_graph);
void mir_interference_free(MirInterference *graph);
/*
 * Returns 1 when an edge exists, 0 when both registers are nodes but
 * no edge exists, and -1 when either register is not a node.
 */
int mir_interference_has_edge(const MirFunctionInterference *function, int vreg_a, int vreg_b);
/* Returns the node degree, or -1 when the register is not a node. */
int mir_interference_degree(const MirFunctionInterference *function, int vreg);
const char *mir_interference_status_string(MirInterferenceStatus status);
#endif
