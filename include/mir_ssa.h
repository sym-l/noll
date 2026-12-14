/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef MIR_SSA_H
#define MIR_SSA_H
#include "mir.h"
#include "mir_validate.h"
/*
 * SSA construction for MIR (first stage).
 *
 * mir_ssa_build() transforms eligible local slots into SSA
 * form in place: every store defines a fresh virtual register,
 * loads read the reaching definition, and MIR_PHI nodes are
 * inserted at iterated dominance frontiers of definition
 * blocks, dead phis are pruned, and single-definition moves
 * are copy-propagated, same-block common subexpressions are
 * eliminated, pure operations on known constants are folded
 * to constants, and dead pure code is removed. Parameters
 * seed the renaming stack with their parameter vreg. Slots that must stay in memory (captured,
 * address-taken, aggregate/array, or not must-defined before
 * every load) are left untouched, so the result is mixed
 * memory/SSA MIR.
 *
 * The transformed module stays valid for the MIR validator
 * and the MIR interpreter (phis execute in parallel on block
 * entry). Liveness treats phi arguments as uses on the
 * corresponding predecessor edges.
 *
 * mir_ssa_eliminate_phis() destroys SSA form before register
 * allocation: for every phi and predecessor it inserts a
 * parallel copy on the edge (staged through fresh temporaries
 * so simultaneous phis cannot clobber each other's sources),
 * then removes the phi instructions.
 */
typedef enum {
    MIR_SSA_OK = 0,
    MIR_SSA_INVALID_MODULE,
    MIR_SSA_OUT_OF_MEMORY,
    MIR_SSA_NOT_SSA
} MirSsaStatus;
MirSsaStatus mir_ssa_build(MirModule *module);
/* Checks the SSA invariants mir_ssa_build() establishes:
 * phi nodes sit at block tops with one argument per
 * predecessor, phi destinations are defined exactly once,
 * and every phi argument is filled in. */
MirSsaStatus mir_ssa_validate(const MirModule *module);
MirSsaStatus mir_ssa_eliminate_phis(MirModule *module);
/* Interval sign analysis: sets known_nonneg on instructions whose
 * defined value is proved >= 0. Best effort: on any failure all
 * flags stay zero and consumers fall back to general code. */
void mir_analyze_nonneg(MirModule *module);
#endif
