/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "x86_abi.h"
#include "x86_frame.h"
typedef struct {
    int is_stack;
    X86Reg reg;
    int stack_offset;
} ArgClass;
typedef struct {
    X86Instruction *items;
    size_t count;
    size_t capacity;
} InstrList;
static X86AbiStatus list_append(InstrList *list, const X86Instruction *instruction){
    if (list->count == list->capacity){
        size_t next_capacity = list->capacity ? list->capacity * 2 : 16;
        if (next_capacity < list->capacity || next_capacity > SIZE_MAX / sizeof(*list->items))
            return X86_ABI_OUT_OF_MEMORY;
        X86Instruction *next = realloc(list->items, next_capacity * sizeof(*next));
        if (!next)
            return X86_ABI_OUT_OF_MEMORY;
        list->items = next;
        list->capacity = next_capacity;
    }
    list->items[list->count++] = *instruction;
    return X86_ABI_OK;
}
static void list_free(InstrList *list){
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}
static void list_instruction_dispose(InstrList *list){
    for (size_t i = 0; i < list->count; i++){
        free(list->items[i].symbol);
        if (list->items[i].arguments){
            for (size_t a = 0; a < list->items[i].argument_count; a++)
                free(list->items[i].arguments[a].symbol);
            free(list->items[i].arguments);
        }
        for (size_t o = 0; o < list->items[i].operand_count && o < 3; o++)
            free(list->items[i].operands[o].symbol);
    }
    list_free(list);
}
static X86Operand reg_op(X86Reg reg, int width, int vreg, MirValueKind kind){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_REGISTER;
    operand.reg = reg;
    operand.base = (X86Reg)-1;
    operand.index = (X86Reg)-1;
    operand.width_bits = width;
    operand.virtual_register = vreg;
    operand.value_kind = kind;
    return operand;
}
static X86Operand rsp_mem_op(int64_t displacement, int width, int vreg, MirValueKind kind){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_MEMORY;
    operand.reg = (X86Reg)-1;
    operand.base = X86_RSP;
    operand.index = X86_REG_NONE;
    operand.label_id = -1;
    operand.slot_id = -1;
    operand.scale = 1;
    operand.displacement = displacement;
    operand.width_bits = width;
    operand.virtual_register = vreg;
    operand.value_kind = kind;
    return operand;
}
static X86Operand rbp_mem_op(int64_t displacement, int width, int vreg, MirValueKind kind){
    X86Operand operand = rsp_mem_op(displacement, width, vreg, kind);
    operand.base = X86_RBP;
    return operand;
}
static X86Instruction make_instr(X86Mnemonic op, const X86Instruction *source){
    X86Instruction instruction;
    memset(&instruction, 0, sizeof(instruction));
    instruction.op = op;
    instruction.source_virtual_register = -1;
    instruction.source_alloc_op = -1;
    if (source){
        instruction.line = source->line;
        instruction.column = source->column;
        instruction.source_virtual_register = source->source_virtual_register;
        instruction.source_alloc_op = source->source_alloc_op;
    }
    instruction.function_id = -1;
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
static X86AbiStatus emit_push(InstrList *list, const X86Instruction *source, X86Operand operand){
    X86Instruction instruction = make_instr(X86_PUSH, source);
    instruction.operands[0] = operand;
    instruction.operand_count = 1;
    instruction.width_bits = 64;
    return list_append(list, &instruction);
}
static X86AbiStatus emit_pop(InstrList *list, const X86Instruction *source, X86Operand operand){
    X86Instruction instruction = make_instr(X86_POP, source);
    instruction.operands[0] = operand;
    instruction.operand_count = 1;
    instruction.width_bits = 64;
    return list_append(list, &instruction);
}
static X86AbiStatus emit_rsp_imm(InstrList *list, const X86Instruction *source, X86Mnemonic op, int64_t amount){
    X86Instruction instruction = make_instr(op, source);
    instruction.operands[0] = reg_op(X86_RSP, 64, -1, MIR_VALUE_INT);
    instruction.operands[1].kind = X86_OPERAND_IMMEDIATE;
    instruction.operands[1].reg = (X86Reg)-1;
    instruction.operands[1].base = (X86Reg)-1;
    instruction.operands[1].index = (X86Reg)-1;
    instruction.operands[1].width_bits = 64;
    instruction.operands[1].immediate = amount;
    instruction.operands[1].virtual_register = -1;
    instruction.operands[1].value_kind = MIR_VALUE_INT;
    instruction.operand_count = 2;
    instruction.width_bits = 64;
    return list_append(list, &instruction);
}
static X86AbiStatus emit_mov2(InstrList *list, const X86Instruction *source, X86Operand destination, X86Operand input){
    X86Instruction instruction = make_instr(destination.value_kind != MIR_VALUE_FLOAT || input.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD, source);
    if (destination.kind == X86_OPERAND_MEMORY || input.kind == X86_OPERAND_MEMORY)
        instruction.op = destination.value_kind != MIR_VALUE_FLOAT ? X86_MOV : X86_MOVSD;
    instruction.operands[0] = destination;
    instruction.operands[1] = input;
    instruction.operand_count = 2;
    instruction.width_bits = destination.width_bits;
    return list_append(list, &instruction);
}
static void classify_args(const MirValueKind *kinds, size_t count, ArgClass *out){
    static const X86Reg int_regs[] = {X86_RDI, X86_RSI, X86_RDX, X86_RCX, X86_R8, X86_R9};
    size_t gp_next = 0;
    size_t xmm_next = 0;
    int stack_offset = 0;
    for (size_t i = 0; i < count; i++){
        if (kinds[i] != MIR_VALUE_FLOAT){
            if (gp_next < 6){
                out[i].is_stack = 0;
                out[i].reg = int_regs[gp_next++];
                out[i].stack_offset = -1;
            } else {
                out[i].is_stack = 1;
                out[i].reg = (X86Reg)-1;
                out[i].stack_offset = stack_offset;
                stack_offset += 8;
            }
        } else {
            if (xmm_next < 8){
                out[i].is_stack = 0;
                out[i].reg = (X86Reg)(X86_XMM0 + (int)xmm_next++);
                out[i].stack_offset = -1;
            } else {
                out[i].is_stack = 1;
                out[i].reg = (X86Reg)-1;
                out[i].stack_offset = stack_offset;
                stack_offset += 8;
            }
        }
    }
}
/* Per-call-site caller-saved preservation. The mask stored for a call
 * is the set of caller-saved physical registers live after that call
 * (excluding the call's own destination register, whose value comes
 * from the callee). Liveness is computed over physical registers on
 * the pre-ABI machine instructions; in the lowered module used by
 * validation the ABI-generated setup/teardown instructions and the
 * capture-walk instructions emitted around capture accesses are
 * skipped, and a capture access's RAX base register is not a use
 * (the walk defines RAX immediately before it). A call's defs for
 * propagation are only its destination register: preserved registers
 * flow through the call, so they must stay live for earlier calls. */
typedef struct {
    uint64_t *masks;
    size_t *block_offsets;
    size_t block_count;
} CallPreserved;
static void mask_add_reg(uint64_t *mask, X86Reg reg){
    if (reg >= 0 && reg < X86_REGISTER_COUNT)
        *mask |= 1ULL << (unsigned)reg;
}
static void operand_use_regs(const X86Operand *operand, uint64_t *use, int lowered){
    if (operand->kind == X86_OPERAND_REGISTER){
        mask_add_reg(use, operand->reg);
    } else if (operand->kind == X86_OPERAND_MEMORY){
        if (!(lowered && operand->base == X86_RAX))
            mask_add_reg(use, operand->base);
        mask_add_reg(use, operand->index);
    }
}
static void operand_def_reg(const X86Operand *operand, uint64_t *def){
    if (operand->kind == X86_OPERAND_REGISTER)
        mask_add_reg(def, operand->reg);
}
static int instruction_skipped_for_liveness(const X86Instruction *instruction, int lowered){
    if (!lowered)
        return 0;
    if (instruction->source_alloc_op == -2)
        return 1;
    return (instruction->source_alloc_op == MIR_ALLOC_CALL || instruction->source_alloc_op == MIR_ALLOC_INDIRECT_CALL || instruction->source_alloc_op == MIR_ALLOC_POW) &&
        instruction->op != X86_CALL;
}
static void instruction_use_def(const X86Instruction *instruction, int lowered, uint64_t *use, uint64_t *def){
    *use = 0;
    *def = 0;
    if (instruction->op == X86_CALL){
        for (size_t a = 0; a < instruction->argument_count; a++)
            operand_use_regs(&instruction->arguments[a], use, lowered);
        if (instruction->operand_count > 1)
            operand_use_regs(&instruction->operands[1], use, lowered);
        if (instruction->operand_count)
            operand_def_reg(&instruction->operands[0], def);
        return;
    }
    if (instruction->op == X86_IDIV){
        mask_add_reg(use, X86_RAX);
        mask_add_reg(use, X86_RDX);
        mask_add_reg(def, X86_RAX);
        mask_add_reg(def, X86_RDX);
        if (instruction->operand_count)
            operand_use_regs(&instruction->operands[0], use, lowered);
        return;
    }
    if (instruction->op == X86_CQO){
        mask_add_reg(use, X86_RAX);
        mask_add_reg(def, X86_RDX);
        return;
    }
    switch (instruction->op){
    case X86_PUSH:
        if (instruction->operand_count)
            operand_use_regs(&instruction->operands[0], use, lowered);
        break;
    case X86_POP:
        if (instruction->operand_count){
            operand_def_reg(&instruction->operands[0], def);
            if (instruction->operands[0].kind == X86_OPERAND_MEMORY)
                operand_use_regs(&instruction->operands[0], use, lowered);
        }
        break;
    case X86_CMP:
    case X86_TEST:
    case X86_UCOMISD:
        for (size_t o = 0; o < instruction->operand_count && o < 3; o++)
            operand_use_regs(&instruction->operands[o], use, lowered);
        break;
    case X86_MOV:
    case X86_MOVSD:
    case X86_MOVD:
    case X86_MOVZX:
    case X86_CVTTSD2SI:
    case X86_CVTSI2SD:
        if (instruction->operand_count > 0){
            operand_def_reg(&instruction->operands[0], def);
            if (instruction->operands[0].kind == X86_OPERAND_MEMORY)
                operand_use_regs(&instruction->operands[0], use, lowered);
        }
        if (instruction->operand_count > 1)
            operand_use_regs(&instruction->operands[1], use, lowered);
        break;
    case X86_ADD:
    case X86_SUB:
    case X86_IMUL:
    case X86_AND:
    case X86_OR:
    case X86_XOR:
    case X86_XORPS:
    case X86_XORPD:
    case X86_ANDPD:
    case X86_ORPD:
    case X86_ADDSD:
    case X86_SUBSD:
    case X86_MULSD:
    case X86_DIVSD:
        if (instruction->operand_count > 0){
            operand_use_regs(&instruction->operands[0], use, lowered);
            operand_def_reg(&instruction->operands[0], def);
        }
        if (instruction->operand_count > 1)
            operand_use_regs(&instruction->operands[1], use, lowered);
        break;
    case X86_XCHG:
        for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
            operand_use_regs(&instruction->operands[o], use, lowered);
            operand_def_reg(&instruction->operands[o], def);
        }
        break;
    case X86_NEG:
    case X86_NOT:
    case X86_SETE:
    case X86_SETNE:
    case X86_SETL:
    case X86_SETLE:
    case X86_SETG:
    case X86_SETGE:
    case X86_SETB:
    case X86_SETBE:
    case X86_SETA:
    case X86_SETAE:
        if (instruction->operand_count){
            operand_use_regs(&instruction->operands[0], use, lowered);
            operand_def_reg(&instruction->operands[0], def);
        }
        break;
    default:
        for (size_t o = 0; o < instruction->operand_count && o < 3; o++)
            operand_use_regs(&instruction->operands[o], use, lowered);
        break;
    }
    for (size_t ic = 0; ic < instruction->implicit_count; ic++){
        mask_add_reg(use, instruction->implicit_registers[ic]);
        mask_add_reg(def, instruction->implicit_registers[ic]);
    }
}
static void call_preserved_free(CallPreserved *preserved){
    if (!preserved)
        return;
    free(preserved->masks);
    free(preserved->block_offsets);
    preserved->masks = NULL;
    preserved->block_offsets = NULL;
}
static X86AbiStatus compute_call_preserved(const X86MachineFunction *function, int lowered, CallPreserved *out){
    memset(out, 0, sizeof(*out));
    out->block_count = function->block_count;
    size_t total = 0;
    for (size_t b = 0; b < function->block_count; b++)
        total += function->blocks[b].instruction_count;
    out->masks = calloc(total ? total : 1, sizeof(*out->masks));
    out->block_offsets = malloc((function->block_count ? function->block_count : 1) * sizeof(*out->block_offsets));
    uint64_t *live_in = calloc(function->block_count ? function->block_count : 1, sizeof(*live_in));
    uint64_t *live_out = calloc(function->block_count ? function->block_count : 1, sizeof(*live_out));
    if (!out->masks || !out->block_offsets || !live_in || !live_out){
        free(live_in);
        free(live_out);
        call_preserved_free(out);
        return X86_ABI_OUT_OF_MEMORY;
    }
    size_t offset = 0;
    for (size_t b = 0; b < function->block_count; b++){
        out->block_offsets[b] = offset;
        offset += function->blocks[b].instruction_count;
    }
    uint64_t caller_saved_mask = 0;
    for (int r = 0; r < X86_REGISTER_COUNT; r++){
        const X86RegisterInfo *info = x86_register_info((X86Reg)r);
        if (info && info->caller_saved)
            caller_saved_mask |= 1ULL << (unsigned)r;
    }
    int changed = 1;
    while (changed){
        changed = 0;
        for (size_t rev = 0; rev < function->block_count; rev++){
            size_t b = function->block_count - 1 - rev;
            const X86BasicBlock *block = &function->blocks[b];
            uint64_t new_out = 0;
            for (size_t s2 = 0; s2 < block->successor_count; s2++){
                int target = block->successor_ids[s2];
                if (target >= 0 && (size_t)target < function->block_count)
                    new_out |= live_in[target];
            }
            if (!block->successor_count && b + 1 < function->block_count &&
                (!block->instruction_count || block->instructions[block->instruction_count - 1].op != X86_RET))
                new_out |= live_in[b + 1];
            uint64_t current = new_out;
            for (size_t ri = 0; ri < block->instruction_count; ri++){
                const X86Instruction *instruction = &block->instructions[block->instruction_count - 1 - ri];
                if (instruction_skipped_for_liveness(instruction, lowered))
                    continue;
                uint64_t use = 0;
                uint64_t def = 0;
                instruction_use_def(instruction, lowered, &use, &def);
                current = use | (current & ~def);
            }
            if (current != live_in[b] || new_out != live_out[b]){
                live_in[b] = current;
                live_out[b] = new_out;
                changed = 1;
            }
        }
    }
    for (size_t b = 0; b < function->block_count; b++){
        const X86BasicBlock *block = &function->blocks[b];
        uint64_t current = live_out[b];
        for (size_t ri = 0; ri < block->instruction_count; ri++){
            size_t i = block->instruction_count - 1 - ri;
            const X86Instruction *instruction = &block->instructions[i];
            if (instruction_skipped_for_liveness(instruction, lowered))
                continue;
            if (instruction->op == X86_CALL){
                uint64_t mask = current & caller_saved_mask;
                if (instruction->operand_count && instruction->operands[0].kind == X86_OPERAND_REGISTER &&
                    instruction->operands[0].reg >= 0 && instruction->operands[0].reg < X86_REGISTER_COUNT)
                    mask &= ~(1ULL << (unsigned)instruction->operands[0].reg);
                out->masks[out->block_offsets[b] + i] = mask;
            }
            uint64_t use = 0;
            uint64_t def = 0;
            instruction_use_def(instruction, lowered, &use, &def);
            current = use | (current & ~def);
        }
    }
    free(live_in);
    free(live_out);
    return X86_ABI_OK;
}
static size_t preserved_from_mask(uint64_t mask, X86Reg *out_regs){
    size_t count = 0;
    for (int r = 0; r < X86_REGISTER_COUNT; r++){
        if ((mask >> (unsigned)r) & 1ULL)
            out_regs[count++] = (X86Reg)r;
    }
    return count;
}
static int is_known_builtin(const char *name, size_t *expected_args){
    static const char *one_arg[] = {"sin", "cos", "tan", "asin", "acos", "atan", "sqrt", "abs", "log", "log10", "log2", "exp", "floor", "ceil", "round"};
    if (strncmp(name, "noll_", 5) == 0)
        name += 5;
    if (strcmp(name, "print") == 0){
        *expected_args = 1;
        return 1;
    }
    if (strcmp(name, "input") == 0){
        *expected_args = 0;
        return 1;
    }
    if (strcmp(name, "pow") == 0){
        *expected_args = 2;
        return 1;
    }
    if (strcmp(name, "alloc") == 0 || strcmp(name, "free") == 0 || strcmp(name, "panic") == 0){
        *expected_args = 1;
        return 1;
    }
    for (size_t i = 0; i < sizeof(one_arg) / sizeof(one_arg[0]); i++){
        if (strcmp(name, one_arg[i]) == 0){
            *expected_args = 1;
            return 1;
        }
    }
    return 0;
}
static const X86MachineFunction *find_machine_function(const X86MachineModule *module, int id){
    for (size_t i = 0; i < module->function_count; i++){
        if (module->functions[i].id == id)
            return &module->functions[i];
    }
    return NULL;
}
/* Collects functions from `from` up to but excluding target_id by
 * following lexical parents. Returns count or -1 if target is not an
 * ancestor of (or equal to) `from`. */
static int lexical_chain(const X86MachineModule *module, const X86MachineFunction *from, int target_id, const X86MachineFunction **chain, size_t max_chain){
    size_t count = 0;
    const X86MachineFunction *current = from;
    while (current && current->id != target_id){
        if (count >= max_chain)
            return -1;
        chain[count++] = current;
        if (current->lexical_parent_id < 0)
            return -1;
        current = find_machine_function(module, current->lexical_parent_id);
    }
    return current ? (int)count : -1;
}
/* A function's static-link slot is read only by capture walks in
 * itself or in lexical descendants that capture. When neither
 * applies, neither the call-site chain reload nor the entry store
 * is needed (top-level functions like fib/down pay both per call
 * for nothing). */
static int function_needs_static_link(const X86MachineModule *module, const X86MachineFunction *function){
    if (function->capture_count)
        return 1;
    for (size_t i = 0; i < module->function_count; i++){
        const X86MachineFunction *candidate = &module->functions[i];
        if (candidate->id == function->id || !candidate->capture_count)
            continue;
        const X86MachineFunction *current = candidate;
        while (current && current->lexical_parent_id >= 0){
            if (current->lexical_parent_id == function->id)
                return 1;
            current = find_machine_function(module, current->lexical_parent_id);
        }
    }
    return 0;
}
static int is_preserved_reg(X86Reg reg, const X86Reg *preserved, size_t preserved_count){
    for (size_t i = 0; i < preserved_count; i++){
        if (preserved[i] == reg)
            return 1;
    }
    return 0;
}

/* ---- System V aggregate passing (extern "C" calls only) ----
 * Eightbytes are classified by noll_types_classify at IR lowering and
 * carried on the call instruction (argument_sizes/argument_classes,
 * return_size/return_classes/return_memory). Register allocation
 * follows the ABI: an aggregate that does not fit entirely in the
 * remaining registers is rolled back to the stack as a whole. */
typedef struct {
    X86Reg target;
    int source_kind; /* 0 register operand, 1 aggregate eightbyte memory, 2 hidden pointer (destination operand) */
    size_t arg;
    int64_t offset;
} AggGpItem;
typedef struct {
    X86Reg target;
    int source_is_memory;
    size_t arg;
    int64_t offset;
    X86Reg source_reg;
} AggSseItem;
static X86Operand reg_base_mem_op(X86Reg base, int64_t displacement, int width, int vreg, MirValueKind kind){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_MEMORY;
    operand.reg = (X86Reg)-1;
    operand.base = base;
    operand.index = X86_REG_NONE;
    operand.label_id = -1;
    operand.slot_id = -1;
    operand.scale = 1;
    operand.displacement = displacement;
    operand.width_bits = width;
    operand.virtual_register = vreg;
    operand.value_kind = kind;
    return operand;
}
static size_t agg_round8(size_t v){ return (v + 7) & ~(size_t)7; }
/* Parallel register moves for integer register arguments:
 * replaces the push-all/pop-to-targets sequence (2 stack ops per
 * argument) with direct movs, resolving register cycles through
 * a scratch register that is neither a source nor a target.
 * Sources may also be memory/immediate operands (emitted after
 * the register moves; they cannot participate in cycles).
 * Caller guarantees no middle stores are pending (see
 * build_call_setup), so call-time rsp layout is unchanged. */
typedef struct {
    X86Reg target;
    X86Operand source;
    MirValueKind kind;
    int pending;
} ParallelMove;
static X86AbiStatus emit_parallel_int_moves(InstrList *setup, const X86Instruction *call, ParallelMove *moves, size_t count, X86Reg scratch){
    X86AbiStatus status = X86_ABI_OK;
    for (size_t i = 0; i < count; i++)
        moves[i].pending = 1;
    size_t remaining = count;
    while (remaining && status == X86_ABI_OK){
        int progress = 0;
        for (size_t i = 0; i < count; i++){
            if (!moves[i].pending)
                continue;
            int blocked = 0;
            if (moves[i].source.kind == X86_OPERAND_REGISTER){
                for (size_t j = 0; j < count; j++){
                    if (j != i && moves[j].pending && moves[j].source.kind == X86_OPERAND_REGISTER &&
                        moves[j].source.reg == moves[i].target){
                        blocked = 1;
                        break;
                    }
                }
            }
            if (blocked)
                continue;
            if (moves[i].source.kind == X86_OPERAND_REGISTER && moves[i].source.reg == moves[i].target){
                moves[i].pending = 0;
                remaining--;
                progress = 1;
                continue;
            }
            status = emit_mov2(setup, call, reg_op(moves[i].target, 64, -1, moves[i].kind), moves[i].source);
            moves[i].pending = 0;
            remaining--;
            progress = 1;
        }
        if (!progress && remaining){
            /* Cycle: park one source in the scratch register. */
            for (size_t i = 0; i < count; i++){
                if (moves[i].pending && moves[i].source.kind == X86_OPERAND_REGISTER){
                    status = emit_mov2(setup, call, reg_op(scratch, 64, -1, moves[i].kind), moves[i].source);
                    moves[i].source = reg_op(scratch, 64, -1, moves[i].kind);
                    break;
                }
            }
        }
    }
    while (remaining){
        /* Unreachable if a scratch was supplied; guard anyway. */
        size_t i = 0;
        while (i < count && !moves[i].pending)
            i++;
        if (i == count)
            break;
        status = emit_mov2(setup, call, reg_op(moves[i].target, 64, -1, moves[i].kind), moves[i].source);
        moves[i].pending = 0;
        remaining--;
    }
    return status;
}
static X86AbiStatus build_call_setup_agg(const X86MachineFunction *caller, const X86Instruction *call, const X86Reg *preserved, size_t preserved_count, InstrList *setup, InstrList *teardown){
    (void)caller;
    size_t count = call->argument_count;
    static const X86Reg gp_regs[] = {X86_RDI, X86_RSI, X86_RDX, X86_RCX, X86_R8, X86_R9};
    /* Per-argument allocation results. */
    int *arg_is_agg = count ? calloc(count, sizeof(*arg_is_agg)) : NULL;
    size_t *arg_stack_off = count ? calloc(count, sizeof(*arg_stack_off)) : NULL;
    int *arg_on_stack = count ? calloc(count, sizeof(*arg_on_stack)) : NULL;
    X86Reg (*arg_eb_reg)[2] = count ? calloc(count, sizeof(*arg_eb_reg)) : NULL;
    int (*arg_eb_stack)[2] = count ? calloc(count, sizeof(*arg_eb_stack)) : NULL;
    AggGpItem *gp_items = calloc(count * 2 + 1, sizeof(*gp_items));
    AggSseItem *sse_items = calloc(count * 2 + 1, sizeof(*sse_items));
    if ((count && (!arg_is_agg || !arg_stack_off || !arg_on_stack || !arg_eb_reg || !arg_eb_stack)) || !gp_items || !sse_items){
        free(arg_is_agg); free(arg_stack_off); free(arg_on_stack); free(arg_eb_reg); free(arg_eb_stack); free(gp_items); free(sse_items);
        return X86_ABI_OUT_OF_MEMORY;
    }
    X86AbiStatus status = X86_ABI_OK;
    for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
        if (call->arguments[i].kind != X86_OPERAND_REGISTER)
            status = X86_ABI_INVALID_CALL;
        if (call->argument_sizes && call->argument_sizes[i]){
            arg_is_agg[i] = 1;
            if (call->arguments[i].kind != X86_OPERAND_REGISTER)
                status = X86_ABI_INVALID_CALL;
        }
    }
    int memory_return = call->return_memory && call->return_size > 0;
    int register_return = call->return_size > 0 && !call->return_memory;
    if ((memory_return || register_return) && (!call->operand_count || call->operands[0].kind != X86_OPERAND_REGISTER))
        status = X86_ABI_INVALID_CALL;
    size_t gp_next = 0, xmm_next = 0, stack_off = 0;
    size_t gp_item_count = 0, sse_item_count = 0;
    if (memory_return){
        if (gp_next >= 6){ free(arg_is_agg); free(arg_stack_off); free(arg_on_stack); free(arg_eb_reg); free(arg_eb_stack); free(gp_items); free(sse_items); return X86_ABI_INVALID_CALL; }
        gp_items[gp_item_count++] = (AggGpItem){gp_regs[gp_next++], 2, 0, 0};
    }
    for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
        int cls0 = call->argument_classes ? call->argument_classes[i * 2] : 0;
        int cls1 = call->argument_classes ? call->argument_classes[i * 2 + 1] : 0;
        size_t size = call->argument_sizes ? call->argument_sizes[i] : 0;
        if (!arg_is_agg[i]){
            if (call->arguments[i].value_kind != MIR_VALUE_FLOAT){
                if (gp_next < 6){
                    gp_items[gp_item_count++] = (AggGpItem){gp_regs[gp_next++], 0, i, 0};
                } else { arg_on_stack[i] = 1; arg_stack_off[i] = stack_off; stack_off += 8; }
            } else {
                if (xmm_next < 8){
                    sse_items[sse_item_count++] = (AggSseItem){(X86Reg)(X86_XMM0 + (int)xmm_next++), 0, i, 0, call->arguments[i].reg};
                } else { arg_on_stack[i] = 1; arg_stack_off[i] = stack_off; stack_off += 8; }
            }
            continue;
        }
        int classes[2] = {cls0, cls1};
        int is_memory = (cls0 == 4 || cls1 == 4 || size > 16);
        size_t nebs = size <= 8 ? 1 : 2;
        int need_gp = 0, need_xmm = 0;
        if (!is_memory){
            for (size_t eb = 0; eb < nebs; eb++){
                if (classes[eb] == 1) need_gp++;
                else if (classes[eb] == 2 || classes[eb] == 3) need_xmm++;
                else if (classes[eb] != 0) is_memory = 1;
            }
            if (!need_gp && !need_xmm) is_memory = 1;
        }
        if (!is_memory && (gp_next + (size_t)need_gp > 6 || xmm_next + (size_t)need_xmm > 8))
            is_memory = 1; /* rollback: whole aggregate to the stack */
        if (is_memory){
            arg_on_stack[i] = 1;
            arg_stack_off[i] = stack_off;
            stack_off = agg_round8(stack_off + size);
            arg_eb_stack[i][0] = 1; arg_eb_stack[i][1] = 1;
            continue;
        }
        for (size_t eb = 0; eb < nebs; eb++){
            int64_t off = (int64_t)(eb * 8);
            if (classes[eb] == 1){
                X86Reg target = gp_regs[gp_next++];
                arg_eb_reg[i][eb] = target;
                gp_items[gp_item_count++] = (AggGpItem){target, 1, i, off};
            } else if (classes[eb] == 2 || classes[eb] == 3){
                X86Reg target = (X86Reg)(X86_XMM0 + (int)xmm_next++);
                arg_eb_reg[i][eb] = target;
                sse_items[sse_item_count++] = (AggSseItem){target, 1, i, off, call->arguments[i].reg};
            }
        }
    }
    size_t stack_bytes = stack_off;
    X86Reg gp_preserved[16]; size_t gp_count = 0;
    X86Reg xmm_preserved[16]; size_t xmm_count = 0;
    for (size_t i = 0; i < preserved_count; i++){
        if (preserved[i] >= X86_XMM0) xmm_preserved[xmm_count++] = preserved[i];
        else gp_preserved[gp_count++] = preserved[i];
    }
    size_t stage_bytes = sse_item_count * 8;
    size_t intpush_bytes = gp_item_count * 8;
    size_t extra_bytes = register_return ? 8 : 0;
    size_t total = gp_count * 8 + xmm_count * 8 + stage_bytes + stack_bytes + intpush_bytes + extra_bytes;
    size_t padding = (16 - (total % 16)) % 16;
    size_t alloc = stack_bytes + padding;
    size_t combined = xmm_count * 8 + stage_bytes + alloc + intpush_bytes + extra_bytes;
    size_t dest_slot_off = intpush_bytes + alloc + xmm_count * 8 + stage_bytes;
    for (size_t i = 0; i < gp_count && status == X86_ABI_OK; i++)
        status = emit_push(setup, call, reg_op(gp_preserved[i], 64, -1, MIR_VALUE_INT));
    for (size_t gi = 0; gi < gp_item_count && status == X86_ABI_OK; gi++){
        AggGpItem *item = &gp_items[gi];
        if (item->source_kind == 2){
            status = emit_push(setup, call, call->operands[0]);
        } else if (item->source_kind == 0){
            status = emit_push(setup, call, call->arguments[item->arg]);
        } else {
            const X86Operand *addr = &call->arguments[item->arg];
            X86Operand mem = reg_base_mem_op(addr->reg, item->offset, 64, addr->virtual_register, MIR_VALUE_INT);
            status = emit_mov2(setup, call, reg_op(X86_RAX, 64, addr->virtual_register, MIR_VALUE_INT), mem);
            if (status == X86_ABI_OK)
                status = emit_push(setup, call, reg_op(X86_RAX, 64, addr->virtual_register, MIR_VALUE_INT));
        }
    }
    if (status == X86_ABI_OK && (call->function_id == -3 || call->function_id == -4) && call->operand_count > 1){
        status = emit_push(setup, call, call->operands[1]);
        if (status == X86_ABI_OK)
            status = emit_pop(setup, call, reg_op(X86_R11, 64, -1, MIR_VALUE_INT));
    }
    /* Same dead-pair elimination as the scalar path: with no
     * stack-argument, preserved-xmm, return-slot or SSE-staging
     * stores between the SUB and the pops, skipping the first
     * SUB/ADD pair leaves the call-time rsp layout identical. */
    int agg_middle_stores = stack_bytes != 0 || xmm_count != 0 ||
        register_return || sse_item_count != 0;
    if (status == X86_ABI_OK && combined && (agg_middle_stores || gp_item_count == 0))
        status = emit_rsp_imm(setup, call, X86_SUB, (int64_t)combined);
    for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
        if (!arg_on_stack[i]) continue;
        if (!arg_is_agg[i]){
            int width = call->arguments[i].value_kind != MIR_VALUE_FLOAT ? 64 : 128;
            X86Operand mem = rsp_mem_op((int64_t)(intpush_bytes + arg_stack_off[i]), width, call->arguments[i].virtual_register, call->arguments[i].value_kind);
            status = emit_mov2(setup, call, mem, call->arguments[i]);
        } else {
            size_t size = call->argument_sizes[i];
            const X86Operand *addr = &call->arguments[i];
            for (size_t off = 0; off < size && status == X86_ABI_OK; off += 8){
                X86Operand src = reg_base_mem_op(addr->reg, (int64_t)off, 64, addr->virtual_register, MIR_VALUE_INT);
                status = emit_mov2(setup, call, reg_op(X86_RAX, 64, addr->virtual_register, MIR_VALUE_INT), src);
                if (status == X86_ABI_OK){
                    X86Operand dst = rsp_mem_op((int64_t)(intpush_bytes + arg_stack_off[i] + off), 64, addr->virtual_register, MIR_VALUE_INT);
                    status = emit_mov2(setup, call, dst, reg_op(X86_RAX, 64, addr->virtual_register, MIR_VALUE_INT));
                }
            }
        }
    }
    for (size_t i = 0; i < xmm_count && status == X86_ABI_OK; i++){
        X86Operand mem = rsp_mem_op((int64_t)(intpush_bytes + alloc + i * 8), 128, -1, MIR_VALUE_FLOAT);
        status = emit_mov2(setup, call, mem, reg_op(xmm_preserved[i], 128, -1, MIR_VALUE_FLOAT));
    }
    if (status == X86_ABI_OK && register_return){
        X86Operand mem = rsp_mem_op((int64_t)dest_slot_off, 64, call->operands[0].virtual_register, MIR_VALUE_INT);
        status = emit_mov2(setup, call, mem, call->operands[0]);
    }
    for (size_t si = 0; si < sse_item_count && status == X86_ABI_OK; si++){
        AggSseItem *item = &sse_items[si];
        X86Operand mem = rsp_mem_op((int64_t)(intpush_bytes + alloc + xmm_count * 8 + si * 8), 128, call->arguments[item->arg].virtual_register, MIR_VALUE_FLOAT);
        if (!item->source_is_memory){
            status = emit_mov2(setup, call, mem, call->arguments[item->arg]);
        } else {
            const X86Operand *addr = &call->arguments[item->arg];
            X86Operand src = reg_base_mem_op(addr->reg, item->offset, 128, addr->virtual_register, MIR_VALUE_FLOAT);
            status = emit_mov2(setup, call, reg_op(X86_XMM0, 128, addr->virtual_register, MIR_VALUE_FLOAT), src);
            if (status == X86_ABI_OK)
                status = emit_mov2(setup, call, mem, reg_op(X86_XMM0, 128, addr->virtual_register, MIR_VALUE_FLOAT));
        }
    }
    if (status == X86_ABI_OK && combined && gp_item_count && agg_middle_stores)
        status = emit_rsp_imm(setup, call, X86_ADD, (int64_t)combined);
    for (size_t rev = gp_item_count; rev > 0 && status == X86_ABI_OK; rev--){
        AggGpItem *item = &gp_items[rev - 1];
        status = emit_pop(setup, call, reg_op(item->target, 64, -1, MIR_VALUE_INT));
    }
    if (status == X86_ABI_OK && combined && gp_item_count)
        status = emit_rsp_imm(setup, call, X86_SUB, (int64_t)combined);
    for (size_t si = 0; si < sse_item_count && status == X86_ABI_OK; si++){
        AggSseItem *item = &sse_items[si];
        X86Operand mem = rsp_mem_op((int64_t)(alloc + xmm_count * 8 + si * 8), 128, call->arguments[item->arg].virtual_register, MIR_VALUE_FLOAT);
        status = emit_mov2(setup, call, reg_op(item->target, 128, call->arguments[item->arg].virtual_register, MIR_VALUE_FLOAT), mem);
    }
    /* Teardown. */
    if (status == X86_ABI_OK && register_return){
        X86Operand src = rsp_mem_op((int64_t)(dest_slot_off - intpush_bytes), 64, call->operands[0].virtual_register, MIR_VALUE_INT);
        status = emit_mov2(teardown, call, reg_op(X86_R11, 64, call->operands[0].virtual_register, MIR_VALUE_INT), src);
        int gp_ret = 0, xmm_ret = 0;
        size_t nebs = call->return_size <= 8 ? 1 : 2;
        for (size_t eb = 0; eb < nebs && status == X86_ABI_OK; eb++){
            int cls = call->return_classes[eb];
            if (cls == 0) continue;
            if (cls == 1){
                X86Reg sreg = gp_ret++ == 0 ? X86_RAX : X86_RDX;
                X86Operand dst = reg_base_mem_op(X86_R11, (int64_t)(eb * 8), 64, call->operands[0].virtual_register, MIR_VALUE_INT);
                status = emit_mov2(teardown, call, dst, reg_op(sreg, 64, -1, MIR_VALUE_INT));
            } else {
                X86Reg sreg = (X86Reg)(X86_XMM0 + xmm_ret++);
                X86Operand dst = reg_base_mem_op(X86_R11, (int64_t)(eb * 8), 128, call->operands[0].virtual_register, MIR_VALUE_FLOAT);
                status = emit_mov2(teardown, call, dst, reg_op(sreg, 128, -1, MIR_VALUE_FLOAT));
            }
        }
        if (status == X86_ABI_OK)
            status = emit_mov2(teardown, call, call->operands[0], reg_op(X86_R11, 64, call->operands[0].virtual_register, MIR_VALUE_INT));
    } else if (status == X86_ABI_OK && memory_return){
        status = emit_mov2(teardown, call, call->operands[0], reg_op(X86_RAX, 64, call->operands[0].virtual_register, MIR_VALUE_INT));
    } else if (status == X86_ABI_OK && call->operand_count){
        X86Operand dest = call->operands[0];
        X86Operand ret = dest.value_kind != MIR_VALUE_FLOAT
            ? reg_op(X86_RAX, 64, dest.virtual_register, dest.value_kind)
            : reg_op(X86_XMM0, 128, dest.virtual_register, MIR_VALUE_FLOAT);
        if (dest.reg != ret.reg)
            status = emit_mov2(teardown, call, dest, ret);
    }
    if (status == X86_ABI_OK && combined)
        status = emit_rsp_imm(teardown, call, X86_ADD, (int64_t)combined);
    for (size_t i = 0; i < xmm_count && status == X86_ABI_OK; i++){
        X86Operand mem = rsp_mem_op((int64_t)(intpush_bytes + alloc + i * 8) - (int64_t)combined, 128, -1, MIR_VALUE_FLOAT);
        status = emit_mov2(teardown, call, reg_op(xmm_preserved[i], 128, -1, MIR_VALUE_FLOAT), mem);
    }
    for (size_t rev = gp_count; rev > 0 && status == X86_ABI_OK; rev--)
        if (status == X86_ABI_OK)
            status = emit_pop(teardown, call, reg_op(gp_preserved[rev - 1], 64, -1, MIR_VALUE_INT));
    free(arg_is_agg); free(arg_stack_off); free(arg_on_stack); free(arg_eb_reg); free(arg_eb_stack); free(gp_items); free(sse_items);
    return status;
}

static X86AbiStatus build_call_setup(const X86MachineModule *module, const X86MachineFunction *caller, const X86MachineFunction *callee, const X86Instruction *call, const X86Reg *preserved, size_t preserved_count, InstrList *setup, InstrList *teardown){
    if ((call->function_id == -2 || call->function_id == -4) && call->argument_sizes){
        int any_agg = call->return_size > 0;
        for (size_t ai = 0; ai < call->argument_count && !any_agg; ai++)
            any_agg = call->argument_sizes[ai] > 0;
        if (any_agg)
            return build_call_setup_agg(caller, call, preserved, preserved_count, setup, teardown);
    }
    size_t count = call->argument_count;
    ArgClass *classes = count ? calloc(count, sizeof(*classes)) : NULL;
    MirValueKind *kinds = count ? malloc(count * sizeof(*kinds)) : NULL;
    if (count && (!classes || !kinds)){
        free(classes);
        free(kinds);
        return X86_ABI_OUT_OF_MEMORY;
    }
    size_t stack_bytes = 0;
    for (size_t i = 0; i < count; i++){
        kinds[i] = call->arguments[i].value_kind;
        if (call->arguments[i].kind != X86_OPERAND_REGISTER){
            free(classes);
            free(kinds);
            return X86_ABI_INVALID_CALL;
        }
    }
    classify_args(kinds, count, classes);
    for (size_t i = 0; i < count; i++){
        if (classes[i].is_stack && (size_t)classes[i].stack_offset + 8 > stack_bytes)
            stack_bytes = (size_t)classes[i].stack_offset + 8;
    }
    X86Reg gp_preserved[16];
    size_t gp_count = 0;
    X86Reg xmm_preserved[16];
    size_t xmm_count = 0;
    for (size_t i = 0; i < preserved_count; i++){
        if (preserved[i] >= X86_XMM0)
            xmm_preserved[xmm_count++] = preserved[i];
        else
            gp_preserved[gp_count++] = preserved[i];
    }
    size_t float_stage_count = 0;
    size_t int_reg_count = 0;
    for (size_t i = 0; i < count; i++){
        if (!classes[i].is_stack && kinds[i] == MIR_VALUE_FLOAT)
            float_stage_count++;
        if (!classes[i].is_stack && kinds[i] != MIR_VALUE_FLOAT)
            int_reg_count++;
    }
    size_t gp_bytes = gp_count * 8;
    size_t xmm_bytes = xmm_count * 8;
    /* A single register-classified floating argument needs no stack
     * staging: with no second floating move to conflict with, it can
     * be moved directly after the preserved registers have been
     * stored (their saved copies are below rsp by then). */
    int direct_float = float_stage_count == 1;
    size_t float_stage_bytes = direct_float ? 0 : float_stage_count * 8;
    int middle_stores = stack_bytes != 0 || xmm_count != 0 ||
        (!direct_float && float_stage_count != 0);
    /* Parallel-mov argument staging (see emit_parallel_int_moves):
     * only fixed up when there are no middle stores, so the
     * combined/intpush layout math below stays valid. A scratch
     * register outside all sources/targets breaks move cycles. */
    int indirect_parked = (call->function_id == -3 || call->function_id == -4) && call->operand_count > 1;
    X86Reg move_scratch = (X86Reg)-1;
    if (!middle_stores && int_reg_count){
        static const X86Reg scratch_candidates[] = {X86_R11, X86_RAX, X86_R10};
        for (size_t c = 0; c < sizeof(scratch_candidates) / sizeof(scratch_candidates[0]) && move_scratch < 0; c++){
            X86Reg cand = scratch_candidates[c];
            int conflict = indirect_parked && cand == X86_R11;
            for (size_t i = 0; i < count && !conflict; i++){
                if (classes[i].is_stack || kinds[i] == MIR_VALUE_FLOAT)
                    continue;
                if (classes[i].reg == cand || call->arguments[i].reg == cand)
                    conflict = 1;
            }
            if (!conflict)
                move_scratch = cand;
        }
    }
    int use_parallel_moves = !middle_stores && int_reg_count > 0 && move_scratch >= 0;
    /* The reserved area below rsp at call time must also cover the
     * pushes of register-classified integer arguments: those pushes
     * are popped again before the call, so stores made while they
     * are still on the stack (stack arguments, preserved xmm
     * registers, staged float arguments) sit intpush_bytes lower
     * than their final offsets and are written at final+intpush.
     * Padding keeps the call-time rsp 16-byte aligned. */
    /* With parallel movs no int argument is ever pushed, so the
     * intpush area vanishes from the call-time layout entirely
     * (padding recomputes alignment without it). */
    size_t intpush_bytes = use_parallel_moves ? 0 : int_reg_count * 8;
    size_t total = gp_bytes + xmm_bytes + float_stage_bytes + stack_bytes + intpush_bytes;
    size_t padding = (16 - (total % 16)) % 16;
    size_t alloc = stack_bytes + padding;
    size_t combined = xmm_bytes + float_stage_bytes + alloc + intpush_bytes;
    X86AbiStatus status = X86_ABI_OK;

    for (size_t i = 0; i < gp_count && status == X86_ABI_OK; i++)
        status = emit_push(setup, call, reg_op(gp_preserved[i], 64, -1, MIR_VALUE_INT));
    if (!use_parallel_moves){
        for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
            if (!classes[i].is_stack && kinds[i] != MIR_VALUE_FLOAT)
                status = emit_push(setup, call, call->arguments[i]);
        }
    }
    if (status == X86_ABI_OK && (call->function_id == -3 || call->function_id == -4) && call->operand_count > 1){
        /* Park the function pointer in R11 where the argument
         * setup below cannot clobber it; R11 is not an argument
         * register and any live value in it is restored from the
         * preserved set in the teardown. */
        status = emit_push(setup, call, call->operands[1]);
        if (status == X86_ABI_OK)
            status = emit_pop(setup, call, reg_op(X86_R11, 64, -1, MIR_VALUE_INT));
    }
    /* The first SUB/ADD pair around the argument pops below only
     * exists so the middle stores (stack arguments, preserved xmm,
     * staged floats) land at final+intpush offsets while the int
     * argument pushes are still on the stack. When there are no
     * such stores, the pair is dead: skipping both leaves rsp at
     * the call exactly as the SUB after the pops (kept) would --
     * base - gp_bytes - combined, padding included -- so call-time
     * alignment and the teardown layout are unchanged. With no
     * register-classified int arguments the second SUB would not
     * be emitted either, so the first SUB (alignment) is kept. */
    /* (middle_stores computed above, before the pushes) */
    if (status == X86_ABI_OK && combined && (middle_stores || int_reg_count == 0))
        status = emit_rsp_imm(setup, call, X86_SUB, (int64_t)combined);
    for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
        if (classes[i].is_stack){
            int width = kinds[i] != MIR_VALUE_FLOAT ? 64 : 128;
            X86Operand memory = rsp_mem_op((int64_t)(intpush_bytes + classes[i].stack_offset), width, call->arguments[i].virtual_register, kinds[i]);
            status = emit_mov2(setup, call, memory, call->arguments[i]);
        }
    }
    for (size_t i = 0; i < xmm_count && status == X86_ABI_OK; i++){
        X86Operand memory = rsp_mem_op((int64_t)(intpush_bytes + alloc + i * 8), 128, -1, MIR_VALUE_FLOAT);
        status = emit_mov2(setup, call, memory, reg_op(xmm_preserved[i], 128, -1, MIR_VALUE_FLOAT));
    }
    if (!direct_float){
        size_t stage_index = 0;
        for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
            if (!classes[i].is_stack && kinds[i] == MIR_VALUE_FLOAT){
                X86Operand memory = rsp_mem_op((int64_t)(intpush_bytes + alloc + xmm_bytes + stage_index * 8), 128, call->arguments[i].virtual_register, MIR_VALUE_FLOAT);
                status = emit_mov2(setup, call, memory, call->arguments[i]);
                stage_index++;
            }
        }
    }
    /* With no register-classified integer arguments there is nothing
     * to pop back up to, so rsp stays lowered across the floating
     * moves and the add/sub pair around them is skipped. */
    if (status == X86_ABI_OK && combined && int_reg_count && middle_stores)
        status = emit_rsp_imm(setup, call, X86_ADD, (int64_t)combined);
    if (status == X86_ABI_OK && use_parallel_moves){
        ParallelMove *moves = malloc((count ? count : 1) * sizeof(*moves));
        if (!moves){
            status = X86_ABI_OUT_OF_MEMORY;
        } else {
            size_t move_count = 0;
            for (size_t i = 0; i < count; i++){
                if (!classes[i].is_stack && kinds[i] != MIR_VALUE_FLOAT){
                    moves[move_count].target = classes[i].reg;
                    moves[move_count].source = call->arguments[i];
                    moves[move_count].kind = kinds[i];
                    moves[move_count].pending = 0;
                    move_count++;
                }
            }
            status = emit_parallel_int_moves(setup, call, moves, move_count, move_scratch);
            free(moves);
        }
    } else {
        for (size_t rev = count; rev > 0 && status == X86_ABI_OK; rev--){
            size_t i = rev - 1;
            if (!classes[i].is_stack && kinds[i] != MIR_VALUE_FLOAT){
                int width = 64;
                status = emit_pop(setup, call, reg_op(classes[i].reg, width, -1, kinds[i]));
            }
        }
    }
    if (status == X86_ABI_OK && combined && int_reg_count)
        status = emit_rsp_imm(setup, call, X86_SUB, (int64_t)combined);
    if (!direct_float){
        size_t stage_index = float_stage_count;
        for (size_t rev = count; rev > 0 && status == X86_ABI_OK; rev--){
            size_t i = rev - 1;
            if (!classes[i].is_stack && kinds[i] == MIR_VALUE_FLOAT){
                stage_index--;
                X86Operand memory = rsp_mem_op((int64_t)(alloc + xmm_bytes + stage_index * 8), 128, call->arguments[i].virtual_register, MIR_VALUE_FLOAT);
                status = emit_mov2(setup, call, reg_op(classes[i].reg, 128, call->arguments[i].virtual_register, MIR_VALUE_FLOAT), memory);
            }
        }
    } else {
        for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
            if (!classes[i].is_stack && kinds[i] == MIR_VALUE_FLOAT &&
                call->arguments[i].reg != classes[i].reg)
                status = emit_mov2(setup, call, reg_op(classes[i].reg, 128, call->arguments[i].virtual_register, MIR_VALUE_FLOAT), call->arguments[i]);
        }
    }
    if (status == X86_ABI_OK && callee && callee->lexical_parent_id >= 0 &&
        function_needs_static_link(module, callee)){
        const X86MachineFunction **chain = malloc((module->function_count ? module->function_count : 1) * sizeof(*chain));
        if (!chain)
            status = X86_ABI_OUT_OF_MEMORY;
        else {
            int chain_count = lexical_chain(module, caller, callee->lexical_parent_id, chain, module->function_count);
            if (chain_count < 0)
                status = X86_ABI_INVALID_CALL;
            else {
                status = emit_mov2(setup, call, reg_op(X86_R10, 64, -1, MIR_VALUE_INT), reg_op(X86_RBP, 64, -1, MIR_VALUE_INT));
                for (int ci = 0; ci < chain_count && status == X86_ABI_OK; ci++){
                    X86Operand memory;
                    memset(&memory, 0, sizeof(memory));
                    memory.kind = X86_OPERAND_MEMORY;
                    memory.reg = (X86Reg)-1;
                    memory.base = X86_R10;
                    memory.index = X86_REG_NONE;
                    memory.scale = 1;
                    memory.displacement = chain[ci]->frame->static_link_offset;
                    memory.slot_id = -1;
                    memory.virtual_register = -1;
                    memory.value_kind = MIR_VALUE_INT;
                    status = emit_mov2(setup, call, reg_op(X86_R10, 64, -1, MIR_VALUE_INT), memory);
                }
            }
            free(chain);
        }
    }
    X86Operand destination = call->operand_count ? call->operands[0] : reg_op(X86_RAX, 64, -1, MIR_VALUE_INT);
    X86Operand return_reg = destination.value_kind != MIR_VALUE_FLOAT ?
        reg_op(X86_RAX, 64, destination.virtual_register, destination.value_kind) :
        reg_op(X86_XMM0, 128, destination.virtual_register, MIR_VALUE_FLOAT);
    if (status == X86_ABI_OK){
        if (!preserved_count){
            if (combined)
                status = emit_rsp_imm(teardown, call, X86_ADD, (int64_t)combined);
            if (status == X86_ABI_OK && destination.reg != return_reg.reg)
                status = emit_mov2(teardown, call, destination, return_reg);
        } else if (!is_preserved_reg(return_reg.reg, preserved, preserved_count) &&
                   (destination.kind != X86_OPERAND_REGISTER ||
                    !is_preserved_reg(destination.reg, preserved, preserved_count))) {
            /* Neither the destination nor the return register is
             * restored from the preserved set, so the return value can
             * stay in its register across the restore and be moved to
             * the destination afterwards; no parking slot is needed. */
            status = emit_rsp_imm(teardown, call, X86_ADD, (int64_t)combined);
            for (size_t i = 0; i < xmm_count && status == X86_ABI_OK; i++){
                X86Operand memory = rsp_mem_op((int64_t)(alloc + i * 8) - (int64_t)combined, 128, -1, MIR_VALUE_FLOAT);
                status = emit_mov2(teardown, call, reg_op(xmm_preserved[i], 128, -1, MIR_VALUE_FLOAT), memory);
            }
            for (size_t rev = gp_count; rev > 0 && status == X86_ABI_OK; rev--)
                status = emit_pop(teardown, call, reg_op(gp_preserved[rev - 1], 64, -1, MIR_VALUE_INT));
            if (status == X86_ABI_OK && destination.kind == X86_OPERAND_REGISTER && destination.reg != return_reg.reg)
                status = emit_mov2(teardown, call, destination, return_reg);
            else if (status == X86_ABI_OK && destination.kind != X86_OPERAND_REGISTER)
                status = emit_mov2(teardown, call, destination, return_reg);
        } else {
            status = emit_rsp_imm(teardown, call, X86_SUB, 8);
            if (status == X86_ABI_OK){
                X86Operand result_slot = rsp_mem_op(0, return_reg.width_bits, destination.virtual_register, destination.value_kind);
                status = emit_mov2(teardown, call, result_slot, return_reg);
            }
            if (status == X86_ABI_OK)
                status = emit_rsp_imm(teardown, call, X86_ADD, (int64_t)(combined + 8));
            for (size_t i = 0; i < xmm_count && status == X86_ABI_OK; i++){
                X86Operand memory = rsp_mem_op((int64_t)(alloc + i * 8) - (int64_t)combined, 128, -1, MIR_VALUE_FLOAT);
                status = emit_mov2(teardown, call, reg_op(xmm_preserved[i], 128, -1, MIR_VALUE_FLOAT), memory);
            }
            for (size_t rev = gp_count; rev > 0 && status == X86_ABI_OK; rev--)
                status = emit_pop(teardown, call, reg_op(gp_preserved[rev - 1], 64, -1, MIR_VALUE_INT));
            if (status == X86_ABI_OK)
                status = emit_rsp_imm(teardown, call, X86_SUB, (int64_t)(combined + 8 + gp_bytes));
            if (status == X86_ABI_OK){
                X86Operand result_slot = rsp_mem_op(0, destination.width_bits, destination.virtual_register, destination.value_kind);
                status = emit_mov2(teardown, call, destination, result_slot);
            }
            if (status == X86_ABI_OK && combined + gp_bytes + 8)
                status = emit_rsp_imm(teardown, call, X86_ADD, (int64_t)(combined + gp_bytes + 8));
        }
    }
    free(classes);
    free(kinds);
    return status;
}
static X86AbiStatus build_entry_moves(const X86MachineModule *module, const X86MachineFunction *function, InstrList *out){
    size_t count = function->parameter_count;
    if (function_needs_static_link(module, function)){
        X86AbiStatus store_status = emit_mov2(out, NULL, rbp_mem_op(function->frame->static_link_offset, 64, -1, MIR_VALUE_INT), reg_op(X86_R10, 64, -1, MIR_VALUE_INT));
        if (store_status != X86_ABI_OK)
            return store_status;
    }
    if (!count)
        return X86_ABI_OK;
    MirValueKind *kinds = malloc(count * sizeof(*kinds));
    ArgClass *classes = calloc(count, sizeof(*classes));
    if (!kinds || !classes){
        free(kinds);
        free(classes);
        return X86_ABI_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < count; i++)
        kinds[i] = function->parameters[i].kind;
    classify_args(kinds, count, classes);
    size_t float_reg_count = 0;
    for (size_t i = 0; i < count; i++){
        if (!classes[i].is_stack && kinds[i] == MIR_VALUE_FLOAT)
            float_reg_count++;
    }
    size_t float_stage_bytes = float_reg_count * 8;
    X86AbiStatus status = X86_ABI_OK;
    /* Fast path: every parameter is register-classified with a
     * register destination and the parallel move is acyclic, so the
     * moves can be emitted directly in an order that never destroys a
     * source register a later move still needs. */
    {
        int fast = count > 0;
        for (size_t i = 0; i < count && fast; i++){
            if (classes[i].is_stack || function->parameters[i].location.kind != X86_OPERAND_REGISTER)
                fast = 0;
        }
        for (size_t i = 0; i < count && fast; i++){
            for (size_t j = i + 1; j < count && fast; j++){
                if (function->parameters[i].location.reg == function->parameters[j].location.reg)
                    fast = 0;
            }
        }
        if (fast){
            unsigned char *remaining = malloc(count);
            size_t *order = malloc(count * sizeof(*order));
            if (!remaining || !order){
                free(remaining);
                free(order);
                free(kinds);
                free(classes);
                return X86_ABI_OUT_OF_MEMORY;
            }
            memset(remaining, 1, count);
            size_t placed = 0;
            int progress = 1;
            while (placed < count && progress){
                progress = 0;
                for (size_t i = 0; i < count; i++){
                    if (!remaining[i])
                        continue;
                    X86Reg dest = function->parameters[i].location.reg;
                    if (dest == classes[i].reg){
                        remaining[i] = 0;
                        order[placed++] = i;
                        progress = 1;
                        continue;
                    }
                    int blocked = 0;
                    for (size_t j = 0; j < count; j++){
                        if (j != i && remaining[j] && classes[j].reg == dest)
                            blocked = 1;
                    }
                    if (!blocked){
                        remaining[i] = 0;
                        order[placed++] = i;
                        progress = 1;
                    }
                }
            }
            if (placed == count){
                for (size_t o = 0; o < count && status == X86_ABI_OK; o++){
                    size_t i = order[o];
                    const X86MachineParameter *param = &function->parameters[i];
                    if (param->location.reg == classes[i].reg)
                        continue;
                    X86Operand source = reg_op(classes[i].reg, param->location.width_bits, -1, param->kind);
                    status = emit_mov2(out, NULL, param->location, source);
                }
                free(remaining);
                free(order);
                free(kinds);
                free(classes);
                return status;
            }
            free(remaining);
            free(order);
        }
    }
    /* Stage register-classified argument registers through the stack
     * so no entry move can destroy a value a later move still needs:
     * integer arguments by pushes, floating arguments by stores into
     * a reserved area below rsp. */
    for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
        if (!classes[i].is_stack && kinds[i] != MIR_VALUE_FLOAT)
            status = emit_push(out, NULL, reg_op(classes[i].reg, 64, -1, MIR_VALUE_INT));
    }
    if (status == X86_ABI_OK && float_stage_bytes)
        status = emit_rsp_imm(out, NULL, X86_SUB, (int64_t)float_stage_bytes);
    {
        size_t stage_index = 0;
        for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
            if (!classes[i].is_stack && kinds[i] == MIR_VALUE_FLOAT){
                X86Operand memory = rsp_mem_op((int64_t)stage_index * 8, 128, function->parameters[i].vreg, MIR_VALUE_FLOAT);
                status = emit_mov2(out, NULL, memory, reg_op(classes[i].reg, 128, -1, MIR_VALUE_FLOAT));
                stage_index++;
            }
        }
    }
    for (size_t i = 0; i < count && status == X86_ABI_OK; i++){
        if (!classes[i].is_stack)
            continue;
        const X86MachineParameter *param = &function->parameters[i];
        X86Operand *location = (X86Operand *)&param->location;
        X86Operand memory = rbp_mem_op(16 + classes[i].stack_offset, param->kind != MIR_VALUE_FLOAT ? 64 : 128, param->vreg, param->kind);
        if (location->kind == X86_OPERAND_REGISTER){
            status = emit_mov2(out, NULL, *location, memory);
        } else {
            X86Operand temp = reg_op(param->kind != MIR_VALUE_FLOAT ? X86_RAX : X86_XMM0, param->kind != MIR_VALUE_FLOAT ? 64 : 128, param->vreg, param->kind);
            status = emit_mov2(out, NULL, temp, memory);
            if (status == X86_ABI_OK)
                status = emit_mov2(out, NULL, *location, temp);
        }
    }
    if (status == X86_ABI_OK && float_stage_bytes)
        status = emit_rsp_imm(out, NULL, X86_ADD, (int64_t)float_stage_bytes);
    for (size_t rev = count; rev > 0 && status == X86_ABI_OK; rev--){
        size_t i = rev - 1;
        if (classes[i].is_stack || kinds[i] != MIR_VALUE_INT)
            continue;
        const X86MachineParameter *param = &function->parameters[i];
        X86Operand *location = (X86Operand *)&param->location;
        if (location->kind == X86_OPERAND_REGISTER){
            status = emit_pop(out, NULL, *location);
        } else {
            X86Operand temp = reg_op(X86_RAX, 64, param->vreg, MIR_VALUE_INT);
            status = emit_pop(out, NULL, temp);
            if (status == X86_ABI_OK)
                status = emit_mov2(out, NULL, *location, temp);
        }
    }
    if (status == X86_ABI_OK && float_stage_bytes){
        status = emit_rsp_imm(out, NULL, X86_SUB, (int64_t)float_stage_bytes);
        size_t stage_index = float_reg_count;
        for (size_t rev = count; rev > 0 && status == X86_ABI_OK; rev--){
            size_t i = rev - 1;
            if (classes[i].is_stack || kinds[i] != MIR_VALUE_FLOAT)
                continue;
            stage_index--;
            const X86MachineParameter *param = &function->parameters[i];
            X86Operand *location = (X86Operand *)&param->location;
            X86Operand memory = rsp_mem_op((int64_t)stage_index * 8, 128, param->vreg, MIR_VALUE_FLOAT);
            if (location->kind == X86_OPERAND_REGISTER){
                status = emit_mov2(out, NULL, *location, memory);
            } else {
                X86Operand temp = reg_op(X86_XMM0, 128, param->vreg, MIR_VALUE_FLOAT);
                status = emit_mov2(out, NULL, temp, memory);
                if (status == X86_ABI_OK)
                    status = emit_mov2(out, NULL, *location, temp);
            }
        }
        if (status == X86_ABI_OK)
            status = emit_rsp_imm(out, NULL, X86_ADD, (int64_t)float_stage_bytes);
    }
    free(kinds);
    free(classes);
    return status;
}
static int operand_equal(const X86Operand *a, const X86Operand *b){
    return a->kind == b->kind && a->reg == b->reg && a->width_bits == b->width_bits &&
        a->immediate == b->immediate && a->float_value == b->float_value &&
        a->base == b->base && a->index == b->index && a->scale == b->scale &&
        a->displacement == b->displacement && a->slot_kind == b->slot_kind &&
        a->slot_id == b->slot_id && a->label_id == b->label_id &&
        a->virtual_register == b->virtual_register && a->value_kind == b->value_kind;
}
static int instruction_equal(const X86Instruction *a, const X86Instruction *b){
    if (a->op != b->op || a->operand_count != b->operand_count || a->width_bits != b->width_bits)
        return 0;
    for (size_t i = 0; i < a->operand_count && i < 3; i++){
        if (!operand_equal(&a->operands[i], &b->operands[i]))
            return 0;
    }
    return 1;
}
static void set_call_clobbers(X86Instruction *call){
    call->implicit_count = 0;
    for (int r = 0; r < X86_REGISTER_COUNT; r++){
        const X86RegisterInfo *info = x86_register_info((X86Reg)r);
        if (info && info->caller_saved)
            call->implicit_registers[call->implicit_count++] = (X86Reg)r;
    }
}
static const X86StackSlot *find_frame_slot(const X86StackFrame *frame, int kind, int id){
    for (size_t i = 0; i < frame->slot_count; i++){
        if (frame->slots[i].slot_kind == kind && frame->slots[i].slot_id == id)
            return &frame->slots[i];
    }
    return NULL;
}
static X86AbiStatus emit_walk_instruction(InstrList *list, const X86Instruction *source, X86Mnemonic op, X86Operand destination, X86Operand input, int has_input){
    X86Instruction instruction = make_instr(op, source);
    instruction.source_alloc_op = -2;
    instruction.operands[0] = destination;
    if (has_input)
        instruction.operands[1] = input;
    instruction.operand_count = has_input ? 2 : 1;
    instruction.width_bits = destination.width_bits;
    return list_append(list, &instruction);
}
static X86Operand rax_mem_op(int64_t displacement, int width, int vreg, MirValueKind kind){
    X86Operand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = X86_OPERAND_MEMORY;
    operand.reg = (X86Reg)-1;
    operand.base = X86_RAX;
    operand.index = X86_REG_NONE;
    operand.scale = 1;
    operand.displacement = displacement;
    operand.width_bits = width;
    operand.virtual_register = vreg;
    operand.value_kind = kind;
    return operand;
}
X86AbiStatus x86_abi_apply(X86MachineModule *module){
    if (!module)
        return X86_ABI_INVALID_MODULE;
    if (module->function_count && !module->functions)
        return X86_ABI_INVALID_MODULE;
    for (size_t f = 0; f < module->function_count; f++){
        X86MachineFunction *function = &module->functions[f];
        if (!function->frame)
            return X86_ABI_INVALID_MODULE;
        for (size_t b = 0; b < function->block_count; b++){
            for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                if (function->blocks[b].instructions[i].op == X86_CALL && function->blocks[b].instructions[i].implicit_count)
                    return X86_ABI_INVALID_MIR;
            }
        }
    }
    for (size_t f = 0; f < module->function_count; f++){
        X86MachineFunction *function = &module->functions[f];
        CallPreserved call_preserved;
        X86AbiStatus preserved_status = compute_call_preserved(function, 0, &call_preserved);
        if (preserved_status != X86_ABI_OK){
            call_preserved_free(&call_preserved);
            return preserved_status;
            }
        for (size_t b = 0; b < function->block_count; b++){
            X86BasicBlock *block = &function->blocks[b];
            InstrList rebuilt;
            memset(&rebuilt, 0, sizeof(rebuilt));
            X86AbiStatus status = X86_ABI_OK;
            for (size_t i = 0; i < block->instruction_count && status == X86_ABI_OK; i++){
                X86Instruction *instruction = &block->instructions[i];
                {
                    const MirCapture *capture = NULL;
                    size_t capture_operand_index = 0;
                    if (instruction->op == X86_MOV || instruction->op == X86_MOVSD || instruction->op == X86_LEA){
                        for (size_t o = 0; o < instruction->operand_count && o < 3 && !capture; o++){
                            const X86Operand *operand = &instruction->operands[o];
                            if (operand->kind != X86_OPERAND_MEMORY || operand->slot_kind != X86_SLOT_LOCAL)
                                continue;
                            for (size_t c = 0; c < function->capture_count; c++){
                                if (function->captures[c].slot_id == operand->slot_id){
                                    capture = &function->captures[c];
                                    capture_operand_index = o;
                                    break;
                                }
                            }
                        }
                    }
                    if (capture){
                        const X86MachineFunction *owner = find_machine_function(module, capture->function_id);
                        const X86StackSlot *owner_slot = NULL;
                        if (owner && owner->frame){
                            int owner_slot_id = -1;
                            for (size_t sl = 0; sl < owner->slot_count; sl++){
                                if (owner->slots[sl].variable_id == capture->variable_id)
                                    owner_slot_id = owner->slots[sl].slot_id;
                            }
                            if (owner_slot_id >= 0)
                                owner_slot = find_frame_slot(owner->frame, X86_SLOT_LOCAL, owner_slot_id);
                        }
                        const X86MachineFunction **chain = malloc((module->function_count ? module->function_count : 1) * sizeof(*chain));
                        if (!owner || !owner_slot || !chain){
                            free(chain);
                            list_instruction_dispose(&rebuilt);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_CALL;
                        }
                        int chain_count = lexical_chain(module, function, owner->id, chain, module->function_count);
                        if (chain_count < 0){
                            free(chain);
                            list_instruction_dispose(&rebuilt);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_CALL;
                        }
                        status = emit_walk_instruction(&rebuilt, instruction, X86_PUSH, reg_op(X86_RAX, 64, -1, MIR_VALUE_INT), reg_op(X86_RAX, 64, -1, MIR_VALUE_INT), 0);
                        if (status == X86_ABI_OK){
                            X86Operand first_mem = rbp_mem_op(function->frame->static_link_offset, 64, -1, MIR_VALUE_INT);
                            status = emit_walk_instruction(&rebuilt, instruction, X86_MOV, reg_op(X86_RAX, 64, -1, MIR_VALUE_INT), first_mem, 1);
                        }
                        for (int ci = 1; ci < chain_count && status == X86_ABI_OK; ci++){
                            X86Operand mem = rax_mem_op(chain[ci]->frame->static_link_offset, 64, -1, MIR_VALUE_INT);
                            status = emit_walk_instruction(&rebuilt, instruction, X86_MOV, reg_op(X86_RAX, 64, -1, MIR_VALUE_INT), mem, 1);
                        }
                        if (status == X86_ABI_OK){
                            X86Instruction copy = *instruction;
                            copy.operands[capture_operand_index] = rax_mem_op(owner_slot->offset, instruction->operands[capture_operand_index].width_bits, instruction->operands[capture_operand_index].virtual_register, instruction->operands[capture_operand_index].value_kind);
                            status = list_append(&rebuilt, &copy);
                        }
                        if (status == X86_ABI_OK)
                            status = emit_walk_instruction(&rebuilt, instruction, X86_POP, reg_op(X86_RAX, 64, -1, MIR_VALUE_INT), reg_op(X86_RAX, 64, -1, MIR_VALUE_INT), 0);
                        free(chain);
                        if (status != X86_ABI_OK){
                            list_instruction_dispose(&rebuilt);
                            call_preserved_free(&call_preserved);
                            return status;
                        }
                        continue;
                    }
                }
                const X86MachineFunction *callee_fn = NULL;
                if (instruction->op == X86_CALL){
                    if (instruction->function_id == -2 || instruction->function_id == -3 || instruction->function_id == -4){
                        /* External C call: name and arity were checked
                         * by the typechecker; nothing to verify here. */
                    } else if (instruction->function_id < 0){
                        size_t expected = 0;
                        if (!instruction->symbol || !is_known_builtin(instruction->symbol, &expected)){
                            list_instruction_dispose(&rebuilt);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_UNSUPPORTED_VARIADIC;
                        }
                        if (instruction->argument_count != expected){
                            list_instruction_dispose(&rebuilt);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_CALL;
                        }
                    } else {
                        int found = 0;
                        for (size_t cf = 0; cf < module->function_count; cf++){
                            if (module->functions[cf].id == instruction->function_id){
                                found = 1;
                                callee_fn = &module->functions[cf];
                                if (instruction->argument_count != module->functions[cf].parameter_count){
                                    list_instruction_dispose(&rebuilt);
                                    call_preserved_free(&call_preserved);
                                    return X86_ABI_INVALID_CALL;
                                }
                                for (size_t a = 0; a < instruction->argument_count; a++){
                                    if (instruction->arguments[a].value_kind != module->functions[cf].parameters[a].kind){
                                        list_instruction_dispose(&rebuilt);
                                        call_preserved_free(&call_preserved);
                                        return X86_ABI_INVALID_CALL;
                                    }
                                }
                            }
                        }
                        if (!found){
                            list_instruction_dispose(&rebuilt);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_CALL;
                        }
                    }
                    InstrList setup;
                    InstrList teardown;
                    memset(&setup, 0, sizeof(setup));
                    memset(&teardown, 0, sizeof(teardown));
                    X86Reg preserved[X86_REGISTER_COUNT];
                    size_t preserved_count = preserved_from_mask(call_preserved.masks[call_preserved.block_offsets[b] + i], preserved);
                    status = build_call_setup(module, function, callee_fn, instruction, preserved, preserved_count, &setup, &teardown);
                    if (status == X86_ABI_OK){
                        for (size_t s = 0; s < setup.count && status == X86_ABI_OK; s++)
                            status = list_append(&rebuilt, &setup.items[s]);
                    }
                    list_free(&setup);
                    if (status == X86_ABI_OK){
                        set_call_clobbers(instruction);
                        status = list_append(&rebuilt, instruction);
                    }
                    if (status == X86_ABI_OK){
                        for (size_t s = 0; s < teardown.count && status == X86_ABI_OK; s++)
                            status = list_append(&rebuilt, &teardown.items[s]);
                    }
                    list_free(&teardown);
                } else {
                    status = list_append(&rebuilt, instruction);
                }
            }
            if (status != X86_ABI_OK){
                list_instruction_dispose(&rebuilt);
                call_preserved_free(&call_preserved);
                return status;
            }
            free(block->instructions);
            block->instructions = rebuilt.items;
            block->instruction_count = rebuilt.count;
        }
        call_preserved_free(&call_preserved);
        InstrList entry_moves;
        memset(&entry_moves, 0, sizeof(entry_moves));
        X86AbiStatus status = build_entry_moves(module, function, &entry_moves);
        if (status == X86_ABI_OK && entry_moves.count && function->block_count){
            X86BasicBlock *block = &function->blocks[0];
            size_t prologue = function->frame->omit_frame_pointer ? function->frame->saved_count : 2 + function->frame->saved_count + (function->frame->local_size > 0 ? 1 : 0);
            if (prologue > block->instruction_count)
                status = X86_ABI_INVALID_MIR;
            else {
                size_t new_count = block->instruction_count + entry_moves.count;
                if (new_count < block->instruction_count || new_count > SIZE_MAX / sizeof(*block->instructions))
                    status = X86_ABI_OUT_OF_MEMORY;
                else {
                    X86Instruction *next = malloc(new_count * sizeof(*next));
                    if (!next)
                        status = X86_ABI_OUT_OF_MEMORY;
                    else {
                        memcpy(next, block->instructions, prologue * sizeof(*next));
                        memcpy(next + prologue, entry_moves.items, entry_moves.count * sizeof(*next));
                        memcpy(next + prologue + entry_moves.count, block->instructions + prologue,
                               (block->instruction_count - prologue) * sizeof(*next));
                        free(block->instructions);
                        block->instructions = next;
                        block->instruction_count = new_count;
                    }
                }
            }
        }
        list_free(&entry_moves);
        if (status != X86_ABI_OK){
            call_preserved_free(&call_preserved);
            return status;
            }
        size_t position = 0;
        for (size_t b = 0; b < function->block_count; b++){
            function->blocks[b].start_index = position;
            position += function->blocks[b].instruction_count;
            function->blocks[b].end_index = position;
        }
    }
    return X86_ABI_OK;
}
X86AbiStatus x86_abi_validate(const X86MachineModule *module){
    if (!module)
        return X86_ABI_INVALID_MODULE;
    if (module->function_count && !module->functions)
        return X86_ABI_INVALID_MODULE;
    X86FrameStatus frame_status = x86_frame_validate(module);
    if (frame_status == X86_FRAME_OUT_OF_MEMORY)
        return X86_ABI_OUT_OF_MEMORY;
    if (frame_status != X86_FRAME_OK){
        return X86_ABI_INVALID_MIR;
    }
    for (size_t f = 0; f < module->function_count; f++){
        const X86MachineFunction *function = &module->functions[f];
        CallPreserved call_preserved;
        X86AbiStatus preserved_status = compute_call_preserved(function, 1, &call_preserved);
        if (preserved_status != X86_ABI_OK){
            call_preserved_free(&call_preserved);
            return preserved_status;
            }
        InstrList entry_moves;
        memset(&entry_moves, 0, sizeof(entry_moves));
        X86AbiStatus status = build_entry_moves(module, function, &entry_moves);
        if (status != X86_ABI_OK){
            list_free(&entry_moves);
            call_preserved_free(&call_preserved);
            return status;
        }
        size_t prologue = function->frame->omit_frame_pointer ? function->frame->saved_count : 2 + function->frame->saved_count + (function->frame->local_size > 0 ? 1 : 0);
        const X86BasicBlock *entry_block = &function->blocks[0];
        if (entry_block->instruction_count < prologue + entry_moves.count){
            list_free(&entry_moves);
            call_preserved_free(&call_preserved);
            return X86_ABI_INVALID_MIR;
        }
        for (size_t i = 0; i < entry_moves.count; i++){
            if (!instruction_equal(&entry_block->instructions[prologue + i], &entry_moves.items[i])){
                list_free(&entry_moves);
                call_preserved_free(&call_preserved);
                return X86_ABI_INVALID_MIR;
            }
        }
        list_free(&entry_moves);
        for (size_t b = 0; b < function->block_count; b++){
            for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                const X86Instruction *instruction = &function->blocks[b].instructions[i];
                for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
                    const X86Operand *operand = &instruction->operands[o];
                    if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind == X86_SLOT_LOCAL){
                        for (size_t c = 0; c < function->capture_count; c++){
                            if (function->captures[c].slot_id == operand->slot_id){
                                call_preserved_free(&call_preserved);
                                return X86_ABI_INVALID_MIR;
                                }
                        }
                    }
                }
            }
        }
        for (size_t b = 0; b < function->block_count; b++){
            const X86BasicBlock *block = &function->blocks[b];
            int64_t rsp_delta = b == 0 ? 8 : 0;
            for (size_t i = 0; i < block->instruction_count; i++){
                const X86Instruction *instruction = &block->instructions[i];
                if (instruction->op == X86_CALL){
                    if (rsp_delta % 16 != 0){
                        call_preserved_free(&call_preserved);
                        return X86_ABI_INVALID_MIR;
                    }
                    if (instruction->function_id == -2 || instruction->function_id == -3 || instruction->function_id == -4){
                        /* External C call: name and arity were checked
                         * by the typechecker; nothing to verify here. */
                    } else if (instruction->function_id < 0){
                        size_t expected_args = 0;
                        if (!instruction->symbol || !is_known_builtin(instruction->symbol, &expected_args)){
                            call_preserved_free(&call_preserved);
                            return X86_ABI_UNSUPPORTED_VARIADIC;
                            }
                        if (instruction->argument_count != expected_args){
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_CALL;
                            }
                    } else if (!find_machine_function(module, instruction->function_id)) {
                        call_preserved_free(&call_preserved);
                        return X86_ABI_INVALID_CALL;
                    }
                    InstrList setup;
                    InstrList teardown;
                    memset(&setup, 0, sizeof(setup));
                    memset(&teardown, 0, sizeof(teardown));
                    const X86MachineFunction *callee_fn = instruction->function_id >= 0 ? find_machine_function(module, instruction->function_id) : NULL;
                    X86Reg preserved[X86_REGISTER_COUNT];
                    size_t preserved_count = preserved_from_mask(call_preserved.masks[call_preserved.block_offsets[b] + i], preserved);
                    X86AbiStatus built = build_call_setup(module, function, callee_fn, instruction, preserved, preserved_count, &setup, &teardown);
                    if (built != X86_ABI_OK){
                        list_free(&setup);
                        list_free(&teardown);
                        call_preserved_free(&call_preserved);
                        return built;
                    }
                    if (i < setup.count || i + 1 + teardown.count > block->instruction_count){
                        list_free(&setup);
                        list_free(&teardown);
                        call_preserved_free(&call_preserved);
                        return X86_ABI_INVALID_MIR;
                    }
                    for (size_t s = 0; s < setup.count; s++){
                        if (!instruction_equal(&block->instructions[i - setup.count + s], &setup.items[s])){
                            list_free(&setup);
                            list_free(&teardown);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_MIR;
                        }
                    }
                    for (size_t s = 0; s < teardown.count; s++){
                        if (!instruction_equal(&block->instructions[i + 1 + s], &teardown.items[s])){
                            
                            list_free(&setup);
                            list_free(&teardown);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_MIR;
                        }
                    }
                    size_t expected_clobbers = 0;
                    for (int r = 0; r < X86_REGISTER_COUNT; r++){
                        const X86RegisterInfo *info = x86_register_info((X86Reg)r);
                        if (info && info->caller_saved)
                            expected_clobbers++;
                    }
                    if (instruction->implicit_count != expected_clobbers){
                        list_free(&setup);
                        list_free(&teardown);
                        call_preserved_free(&call_preserved);
                        return X86_ABI_INVALID_MIR;
                    }
                    size_t clobber_index = 0;
                    for (int r = 0; r < X86_REGISTER_COUNT; r++){
                        const X86RegisterInfo *info = x86_register_info((X86Reg)r);
                        if (info && info->caller_saved){
                            if (instruction->implicit_registers[clobber_index++] != (X86Reg)r){
                                list_free(&setup);
                                list_free(&teardown);
                                call_preserved_free(&call_preserved);
                                return X86_ABI_INVALID_MIR;
                            }
                        }
                    }
                    if (instruction->function_id == -2 || instruction->function_id == -3 || instruction->function_id == -4){
                        /* External C call: name and arity were checked
                         * by the typechecker; nothing to verify here. */
                    } else if (instruction->function_id < 0){
                        size_t expected = 0;
                        if (!instruction->symbol || !is_known_builtin(instruction->symbol, &expected)){
                            list_free(&setup);
                            list_free(&teardown);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_UNSUPPORTED_VARIADIC;
                        }
                        if (instruction->argument_count != expected){
                            list_free(&setup);
                            list_free(&teardown);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_CALL;
                        }
                    } else {
                        int found = 0;
                        for (size_t cf = 0; cf < module->function_count; cf++){
                            if (module->functions[cf].id == instruction->function_id){
                                found = 1;
                                callee_fn = &module->functions[cf];
                                if (instruction->argument_count != module->functions[cf].parameter_count){
                                    list_free(&setup);
                                    list_free(&teardown);
                                    call_preserved_free(&call_preserved);
                                    return X86_ABI_INVALID_CALL;
                                }
                            }
                        }
                        if (!found){
                            list_free(&setup);
                            list_free(&teardown);
                            call_preserved_free(&call_preserved);
                            return X86_ABI_INVALID_CALL;
                        }
                    }
                    list_free(&setup);
                    list_free(&teardown);
                    i += teardown.count;
                    rsp_delta = 0;
                    continue;
                }
                if (instruction->op == X86_PUSH)
                    rsp_delta -= 8;
                else if (instruction->op == X86_POP)
                    rsp_delta += 8;
                else if ((instruction->op == X86_SUB || instruction->op == X86_ADD) && instruction->operand_count == 2 &&
                         instruction->operands[0].kind == X86_OPERAND_REGISTER && instruction->operands[0].reg == X86_RSP &&
                         instruction->operands[1].kind == X86_OPERAND_IMMEDIATE){
                    rsp_delta += instruction->op == X86_SUB ? -instruction->operands[1].immediate : instruction->operands[1].immediate;
                }
            }
        }
        call_preserved_free(&call_preserved);
    }
    return X86_ABI_OK;
}
const char *x86_abi_status_string(X86AbiStatus status){
    switch (status){
    case X86_ABI_OK: return "ok";
    case X86_ABI_INVALID_MODULE: return "invalid module";
    case X86_ABI_INVALID_MIR: return "invalid MIR";
    case X86_ABI_INVALID_CALL: return "invalid call";
    case X86_ABI_UNSUPPORTED_VARIADIC: return "unsupported variadic call";
    case X86_ABI_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
