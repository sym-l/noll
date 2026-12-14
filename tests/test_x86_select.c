#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "parser.h"
#include "tokenizer.h"
#include "ast.h"
#include "ir.h"
#include "ir_lower.h"
#include "mir.h"
#include "mir_interference.h"
#include "mir_alloc.h"
#include "mir_rewrite.h"
#include "mir_interpreter.h"
#include "x86_target.h"
#include "x86_mir.h"
#include "x86_select.h"
#include <math.h>
#include "mir_liveness.h"
#include "mir_lower.h"
#include "mir_validate.h"
#include "mir_ssa.h"
static char *xstrdup(const char *text){
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    assert(copy != NULL);
    memcpy(copy, text, length + 1);
    return copy;
}
static MirModule *hand_module(size_t function_count){
    MirModule *module = calloc(1, sizeof(*module));
    assert(module != NULL);
    if (function_count){
        module->functions = calloc(function_count, sizeof(*module->functions));
        assert(module->functions != NULL);
        module->function_count = function_count;
    }
    return module;
}
static MirFunction *hand_function(MirModule *module, size_t index, const char *name, MirValueKind return_kind){
    MirFunction *function = &module->functions[index];
    function->id = (int)index;
    function->lexical_parent_id = -1;
    function->name = xstrdup(name);
    function->return_kind = return_kind;
    return function;
}
static MirBasicBlock *hand_block(MirFunction *function, size_t instruction_count){
    MirBasicBlock *blocks = realloc(function->blocks, (function->block_count + 1) * sizeof(*blocks));
    assert(blocks != NULL);
    function->blocks = blocks;
    MirBasicBlock *block = &blocks[function->block_count];
    memset(block, 0, sizeof(*block));
    block->id = (int)function->block_count;
    block->instructions = calloc(instruction_count, sizeof(*block->instructions));
    assert(block->instructions != NULL);
    block->instruction_count = instruction_count;
    for (size_t i = 0; i < instruction_count; i++){
        MirInstruction *instruction = &block->instructions[i];
        instruction->destination = -1;
        instruction->source1 = -1;
        instruction->source2 = -1;
        instruction->slot_id = -1;
        instruction->label_id = -1;
        instruction->function_id = -1;
        instruction->kind = MIR_VALUE_FLOAT;
        instruction->line = 1;
        instruction->column = 1;
    }
    function->block_count++;
    return block;
}
static void hand_instr(MirBasicBlock *block, size_t index, MirOp op, int destination, int source1, int source2){
    MirInstruction *instruction = &block->instructions[index];
    instruction->op = op;
    instruction->destination = destination;
    instruction->source1 = source1;
    instruction->source2 = source2;
}
static void hand_finalize(MirFunction *function){
    size_t position = 0;
    for (size_t b = 0; b < function->block_count; b++){
        MirBasicBlock *block = &function->blocks[b];
        block->start_index = position;
        position += block->instruction_count;
        block->end_index = position;
        const MirInstruction *terminator = &block->instructions[block->instruction_count - 1];
        block->has_return = terminator->op == MIR_RETURN;
        int successors[2];
        size_t count = 0;
        if (terminator->op == MIR_JUMP){
            successors[count++] = terminator->label_id;
        } else if (terminator->op == MIR_BRANCH){
            successors[count++] = terminator->label_id;
            if ((int)b + 1 != terminator->label_id)
                successors[count++] = (int)b + 1;
        }
        if (count){
            block->successor_ids = malloc(count * sizeof(*block->successor_ids));
            assert(block->successor_ids != NULL);
            memcpy(block->successor_ids, successors, count * sizeof(*successors));
            block->successor_count = count;
        }
    }
    for (size_t b = 0; b < function->block_count; b++){
        MirBasicBlock *block = &function->blocks[b];
        for (size_t s = 0; s < block->successor_count; s++){
            int target = block->successor_ids[s];
            MirBasicBlock *target_block = &function->blocks[target];
            int *next = realloc(target_block->predecessor_ids, (target_block->predecessor_count + 1) * sizeof(*next));
            assert(next != NULL);
            target_block->predecessor_ids = next;
            target_block->predecessor_ids[target_block->predecessor_count++] = (int)b;
        }
    }
    if (function->block_count){
        size_t *stack = malloc(function->block_count * sizeof(*stack));
        assert(stack != NULL);
        size_t depth = 0;
        stack[depth++] = 0;
        function->blocks[0].reachable = 1;
        while (depth){
            size_t current = stack[--depth];
            MirBasicBlock *block = &function->blocks[current];
            for (size_t s = 0; s < block->successor_count; s++){
                size_t target = (size_t)block->successor_ids[s];
                if (!function->blocks[target].reachable){
                    function->blocks[target].reachable = 1;
                    stack[depth++] = target;
                }
            }
        }
        free(stack);
    }
}
static MirAllocation *allocate_ok(const MirModule *module, const MirRegisterPool *pool){
    MirAllocation *allocation = NULL;
    assert(mir_allocate(module, pool, &allocation) == MIR_ALLOC_OK);
    assert(allocation != NULL);
    assert(mir_allocation_validate(module, pool, allocation) == MIR_ALLOC_OK);
    return allocation;
}
typedef struct {
    MirValueKind kind;
    int64_t integer;
    double floating;
} MValue;
typedef struct MFrame {
    const X86MachineFunction *function;
    struct MFrame *parent;
    int64_t gp[16];
    unsigned char gp_defined[16];
    double xmm[16];
    unsigned char xmm_defined[16];
    MValue *slots;
    unsigned char *slot_defined;
    MValue *spills;
    unsigned char *spill_defined;
    size_t spill_count;
    int64_t rsp_offset;
    int64_t mem_keys[64];
    MValue mem_values[64];
    unsigned char mem_defined[64];
    size_t mem_count;
} MFrame;
typedef struct {
    const X86MachineModule *module;
    const MirRegisterPool *pool;
    unsigned long long steps;
    int zf, sf, cf, of, pf;
    MFrame *top;
} MCtx;
static MValue m_int(int64_t value){
    MValue out;
    out.kind = MIR_VALUE_INT;
    out.integer = value;
    out.floating = 0.0;
    return out;
}
static MValue m_float(double value){
    MValue out;
    out.kind = MIR_VALUE_FLOAT;
    out.integer = 0;
    out.floating = value;
    return out;
}
static int m_slot_index(const X86MachineFunction *function, int slot_id){
    for (size_t i = 0; i < function->slot_count; i++){
        if (function->slots[i].slot_id == slot_id)
            return (int)i;
    }
    return -1;
}
static int m_slot_index_by_variable(const X86MachineFunction *function, int variable_id){
    for (size_t i = 0; i < function->slot_count; i++){
        if (function->slots[i].variable_id == variable_id)
            return (int)i;
    }
    return -1;
}
static int m_resolve_slot(MFrame *frame, int slot_id, MFrame **owner_out, size_t *index_out){
    for (size_t i = 0; i < frame->function->capture_count; i++){
        const MirCapture *capture = &frame->function->captures[i];
        if (capture->slot_id != slot_id)
            continue;
        for (MFrame *ancestor = frame->parent; ancestor; ancestor = ancestor->parent){
            if (ancestor->function->id != capture->function_id)
                continue;
            int index = m_slot_index_by_variable(ancestor->function, capture->variable_id);
            if (index < 0)
                return 0;
            return m_resolve_slot(ancestor, ancestor->function->slots[index].slot_id, owner_out, index_out);
        }
        return 0;
    }
    int index = m_slot_index(frame->function, slot_id);
    if (index < 0)
        return 0;
    *owner_out = frame;
    *index_out = (size_t)index;
    return 1;
}
static int m_mem_get(MFrame *frame, const X86Operand *operand, MValue *out){
    if (operand->symbol && strcmp(operand->symbol, "__noll_sign_mask") == 0){
        uint64_t bits = 0x8000000000000000ULL;
        double value;
        memcpy(&value, &bits, sizeof(value));
        *out = m_float(value);
        return 1;
    }
    if (operand->slot_kind == X86_SLOT_SPILL){
        if (operand->slot_id < 0 || (size_t)operand->slot_id >= frame->spill_count || !frame->spill_defined[operand->slot_id])
            return 0;
        *out = frame->spills[operand->slot_id];
        return 1;
    }
    return 0;
}
static int m_operand_get(MCtx *ctx, MFrame *frame, const X86Operand *operand, MValue *out);
static int m_local_get(MFrame *frame, const X86Operand *operand, MValue *out){
    MFrame *owner = NULL;
    size_t index = 0;
    if (!m_resolve_slot(frame, operand->slot_id, &owner, &index) || !owner->slot_defined[index])
        return 0;
    *out = owner->slots[index];
    return 1;
}
static int m_operand_get(MCtx *ctx, MFrame *frame, const X86Operand *operand, MValue *out){
    (void)ctx;
    switch (operand->kind){
    case X86_OPERAND_REGISTER:
        if (operand->value_kind == MIR_VALUE_FLOAT || operand->reg >= X86_XMM0){
            int index = operand->reg - X86_XMM0;
            if (index < 0 || index >= 16 || !frame->xmm_defined[index])
                return 0;
            *out = m_float(frame->xmm[index]);
            return 1;
        }
        if (!frame->gp_defined[operand->reg])
            return 0;
        if (operand->width_bits == 8)
            *out = m_int(frame->gp[operand->reg] & 0xFF);
        else if (operand->width_bits == 32)
            *out = m_int((int64_t)(uint32_t)frame->gp[operand->reg]);
        else
            *out = m_int(frame->gp[operand->reg]);
        return 1;
    case X86_OPERAND_IMMEDIATE:
        *out = operand->value_kind == MIR_VALUE_FLOAT ? m_float(operand->float_value) : m_int(operand->immediate);
        return 1;
    case X86_OPERAND_MEMORY:
        if (operand->base == X86_RSP && operand->slot_kind == X86_SLOT_NONE){
            int64_t key = frame->rsp_offset + operand->displacement;
            for (size_t i = 0; i < frame->mem_count; i++){
                if (frame->mem_keys[i] == key && frame->mem_defined[i]){
                    *out = frame->mem_values[i];
                    return 1;
                }
            }
            return 0;
        }
        if (operand->slot_kind == X86_SLOT_SPILL)
            return m_mem_get(frame, operand, out);
        if (operand->symbol)
            return m_mem_get(frame, operand, out);
        return m_local_get(frame, operand, out);
    default:
        return 0;
    }
}
static int m_operand_set(MCtx *ctx, MFrame *frame, const X86Operand *operand, MValue value){
    (void)ctx;
    if (operand->kind == X86_OPERAND_REGISTER){
        if (operand->value_kind == MIR_VALUE_FLOAT || operand->reg >= X86_XMM0){
            int index = operand->reg - X86_XMM0;
            if (index < 0 || index >= 16)
                return 0;
            frame->xmm[index] = value.floating;
            frame->xmm_defined[index] = 1;
            return 1;
        }
        if (operand->reg < 0 || operand->reg >= 16)
            return 0;
        if (operand->width_bits == 8)
            frame->gp[operand->reg] = (frame->gp[operand->reg] & ~0xFFLL) | (value.integer & 0xFF);
        else if (operand->width_bits == 32)
            frame->gp[operand->reg] = (int64_t)(uint32_t)value.integer;
        else
            frame->gp[operand->reg] = value.integer;
        frame->gp_defined[operand->reg] = 1;
        return 1;
    }
    if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind == X86_SLOT_SPILL){
        if (operand->slot_id < 0 || (size_t)operand->slot_id >= frame->spill_count)
            return 0;
        frame->spills[operand->slot_id] = value;
        frame->spill_defined[operand->slot_id] = 1;
        return 1;
    }
    if (operand->kind == X86_OPERAND_MEMORY && operand->base == X86_RSP && operand->slot_kind == X86_SLOT_NONE){
        int64_t key = frame->rsp_offset + operand->displacement;
        for (size_t i = 0; i < frame->mem_count; i++){
            if (frame->mem_keys[i] == key){
                frame->mem_values[i] = value;
                frame->mem_defined[i] = 1;
                return 1;
            }
        }
        if (frame->mem_count >= 64)
            return 0;
        frame->mem_keys[frame->mem_count] = key;
        frame->mem_values[frame->mem_count] = value;
        frame->mem_defined[frame->mem_count] = 1;
        frame->mem_count++;
        return 1;
    }
    if (operand->kind == X86_OPERAND_MEMORY){
        MFrame *owner = NULL;
        size_t index = 0;
        if (!m_resolve_slot(frame, operand->slot_id, &owner, &index))
            return 0;
        owner->slots[index] = value;
        owner->slot_defined[index] = 1;
        return 1;
    }
    return 0;
}
static size_t m_spill_count(const X86MachineFunction *function){
    size_t count = 1;
    for (size_t b = 0; b < function->block_count; b++){
        for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
            const X86Instruction *instruction = &function->blocks[b].instructions[i];
            for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
                if (instruction->operands[o].slot_kind == X86_SLOT_SPILL && instruction->operands[o].slot_id >= (int)count)
                    count = (size_t)instruction->operands[o].slot_id + 1;
            }
            for (size_t a = 0; a < instruction->argument_count; a++){
                if (instruction->arguments[a].slot_kind == X86_SLOT_SPILL && instruction->arguments[a].slot_id >= (int)count)
                    count = (size_t)instruction->arguments[a].slot_id + 1;
            }
        }
    }
    return count;
}
static int m_execute(MCtx *ctx, const X86MachineFunction *function, const MValue *arguments, size_t argument_count, unsigned depth, MValue *result);
static int m_call(MCtx *ctx, MFrame *frame, const X86Instruction *instruction, unsigned depth, MValue *result){
    MValue args[16];
    size_t count = instruction->argument_count;
    if (count > 16)
        return 0;
    for (size_t i = 0; i < count; i++){
        if (!m_operand_get(ctx, frame, &instruction->arguments[i], &args[i]))
            return 0;
    }
    if (instruction->function_id < 0){
        double value = 0.0;
        if (strcmp(instruction->symbol, "noll_pow") == 0 && count == 2) value = pow(args[0].floating, args[1].floating);
        else if (strcmp(instruction->symbol, "sin") == 0) value = sin(args[0].floating);
        else if (strcmp(instruction->symbol, "cos") == 0) value = cos(args[0].floating);
        else if (strcmp(instruction->symbol, "noll_sqrt") == 0) value = sqrt(args[0].floating);
        else if (strcmp(instruction->symbol, "floor") == 0) value = floor(args[0].floating);
        else if (strcmp(instruction->symbol, "abs") == 0) value = fabs(args[0].floating);
        else return 0;
        *result = m_float(value);
        return 1;
    }
    if (depth >= 256)
        return 0;
    for (size_t f = 0; f < ctx->module->function_count; f++){
        if (ctx->module->functions[f].id == instruction->function_id)
            return m_execute(ctx, &ctx->module->functions[f], args, count, depth + 1, result);
    }
    return 0;
}
static void m_set_cmp_int(MCtx *ctx, int64_t left, int64_t right){
    ctx->zf = left == right;
    ctx->sf = left < right;
    ctx->cf = (uint64_t)left < (uint64_t)right;
    ctx->of = (left < 0) != (right < 0) && ((left - right) < 0) != (left < 0);
    ctx->pf = 0;
}
static int m_condition(MCtx *ctx, X86Mnemonic op){
    switch (op){
    case X86_JE: case X86_SETE: return ctx->zf;
    case X86_JNE: case X86_SETNE: return !ctx->zf;
    case X86_JL: case X86_SETL: return ctx->sf != ctx->of;
    case X86_JLE: case X86_SETLE: return ctx->zf || (ctx->sf != ctx->of);
    case X86_JG: case X86_SETG: return !ctx->zf && (ctx->sf == ctx->of);
    case X86_JGE: case X86_SETGE: return ctx->sf == ctx->of;
    case X86_JB: case X86_SETB: return ctx->cf;
    case X86_JBE: case X86_SETBE: return ctx->cf || ctx->zf;
    case X86_JA: case X86_SETA: return !ctx->cf && !ctx->zf;
    default: return !ctx->cf;
    }
}
static int m_execute(MCtx *ctx, const X86MachineFunction *function, const MValue *arguments, size_t argument_count, unsigned depth, MValue *result){
    MFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.function = function;
    frame.slots = calloc(function->slot_count ? function->slot_count : 1, sizeof(*frame.slots));
    frame.slot_defined = calloc(function->slot_count ? function->slot_count : 1, sizeof(*frame.slot_defined));
    frame.spill_count = m_spill_count(function);
    frame.spills = calloc(frame.spill_count, sizeof(*frame.spills));
    frame.spill_defined = calloc(frame.spill_count, sizeof(*frame.spill_defined));
    if (!frame.slots || !frame.slot_defined || !frame.spills || !frame.spill_defined)
        return 0;
    int ok = 1;
    for (size_t i = 0; i < argument_count && ok; i++){
        const X86Operand *location = &function->parameters[i].location;
        if (location->kind == X86_OPERAND_MEMORY && location->slot_kind == X86_SLOT_SPILL){
            if (location->slot_id >= 0 && (size_t)location->slot_id < frame.spill_count){
                frame.spills[location->slot_id] = arguments[i];
                frame.spill_defined[location->slot_id] = 1;
            } else ok = 0;
        } else {
            ok = m_operand_set(ctx, &frame, location, arguments[i]);
        }
    }
    frame.parent = ctx->top;
    ctx->top = &frame;
    size_t block_id = 0;
    size_t pc = 0;
    int returned = 0;
    while (ok && !returned){
        if (block_id >= function->block_count || pc >= function->blocks[block_id].instruction_count){
            ok = 0;
            break;
        }
        if (++ctx->steps > 1000000){
            ok = 0;
            break;
        }
        const X86Instruction *instruction = &function->blocks[block_id].instructions[pc];
        MValue left;
        MValue right;
        MValue value;
        left = m_int(0);
        right = m_int(0);
        value = m_int(0);
        switch (instruction->op){
        case X86_MOV:
        case X86_MOVSD:
        case X86_MOVD:
            ok = m_operand_get(ctx, &frame, &instruction->operands[1], &value) &&
                 m_operand_set(ctx, &frame, &instruction->operands[0], instruction->op == X86_MOVD && instruction->operands[1].reg >= 0 && instruction->operands[1].reg < 16 && instruction->operands[1].value_kind == MIR_VALUE_INT ? m_float((double)(uint32_t)value.integer) : value);
            pc++;
            break;
        case X86_XCHG:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok){
                ok = m_operand_set(ctx, &frame, &instruction->operands[0], right) &&
                     m_operand_set(ctx, &frame, &instruction->operands[1], left);
            }
            pc++;
            break;
        case X86_MOVZX:
            ok = m_operand_get(ctx, &frame, &instruction->operands[1], &value) &&
                 m_operand_set(ctx, &frame, &instruction->operands[0], m_int((uint32_t)value.integer));
            pc++;
            break;
        case X86_ADD:
        case X86_SUB:
            if (instruction->operands[0].kind == X86_OPERAND_REGISTER && instruction->operands[0].reg == X86_RSP &&
                instruction->operands[1].kind == X86_OPERAND_IMMEDIATE){
                frame.rsp_offset += instruction->op == X86_SUB ? -instruction->operands[1].immediate : instruction->operands[1].immediate;
                pc++;
                break;
            }
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok){
                int64_t out = instruction->op == X86_ADD ? left.integer + right.integer : left.integer - right.integer;
                ok = m_operand_set(ctx, &frame, &instruction->operands[0], m_int(out));
            }
            pc++;
            break;
        case X86_IMUL:
        case X86_AND:
        case X86_OR:
        case X86_XOR:
            if (instruction->operands[0].kind == X86_OPERAND_REGISTER && instruction->operands[1].kind == X86_OPERAND_REGISTER &&
                instruction->operands[0].reg == instruction->operands[1].reg){
                ok = m_operand_set(ctx, &frame, &instruction->operands[0], m_int(0));
                pc++;
                break;
            }
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok){
                int64_t out = 0;
                switch (instruction->op){
                case X86_ADD: out = left.integer + right.integer; break;
                case X86_SUB: out = left.integer - right.integer; break;
                case X86_IMUL: out = left.integer * right.integer; break;
                case X86_AND: out = left.integer & right.integer; break;
                case X86_OR: out = left.integer | right.integer; break;
                default: out = left.integer ^ right.integer; break;
                }
                ok = m_operand_set(ctx, &frame, &instruction->operands[0], m_int(out));
            }
            pc++;
            break;
        case X86_ADDSD:
        case X86_SUBSD:
        case X86_MULSD:
        case X86_DIVSD:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok){
                double out = instruction->op == X86_ADDSD ? left.floating + right.floating :
                    instruction->op == X86_SUBSD ? left.floating - right.floating :
                    instruction->op == X86_MULSD ? left.floating * right.floating : left.floating / right.floating;
                ok = m_operand_set(ctx, &frame, &instruction->operands[0], m_float(out));
            }
            pc++;
            break;
        case X86_XORPS:
            ok = m_operand_set(ctx, &frame, &instruction->operands[0], m_float(0.0));
            pc++;
            break;
        case X86_XORPD:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok){
                uint64_t a, b, out;
                memcpy(&a, &left.floating, sizeof(a));
                memcpy(&b, &right.floating, sizeof(b));
                out = a ^ b;
                memcpy(&value.floating, &out, sizeof(value.floating));
                value.kind = MIR_VALUE_FLOAT;
                ok = m_operand_set(ctx, &frame, &instruction->operands[0], value);
            }
            pc++;
            break;
        case X86_ANDPD:
        case X86_ORPD:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok){
                uint64_t a, b, out;
                memcpy(&a, &left.floating, sizeof(a));
                memcpy(&b, &right.floating, sizeof(b));
                out = instruction->op == X86_ANDPD ? (a & b) : (a | b);
                memcpy(&value.floating, &out, sizeof(value.floating));
                value.kind = MIR_VALUE_FLOAT;
                ok = m_operand_set(ctx, &frame, &instruction->operands[0], value);
            }
            pc++;
            break;
        case X86_CMP:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok)
                m_set_cmp_int(ctx, left.integer, right.integer);
            pc++;
            break;
        case X86_TEST:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok){
                int64_t both = left.integer & right.integer;
                ctx->zf = both == 0;
                ctx->sf = both < 0;
                ctx->cf = 0;
                ctx->of = 0;
                ctx->pf = 0;
            }
            pc++;
            break;
        case X86_UCOMISD:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &left) && m_operand_get(ctx, &frame, &instruction->operands[1], &right);
            if (ok){
                ctx->zf = left.floating == right.floating;
                ctx->cf = left.floating < right.floating;
                ctx->pf = 0;
                ctx->of = 0;
                ctx->sf = 0;
            }
            pc++;
            break;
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
            ok = m_operand_set(ctx, &frame, &instruction->operands[0], m_int(m_condition(ctx, instruction->op) ? 1 : 0));
            pc++;
            break;
        case X86_NEG:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &value) &&
                 m_operand_set(ctx, &frame, &instruction->operands[0], m_int(-value.integer));
            pc++;
            break;
        case X86_NOT:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &value) &&
                 m_operand_set(ctx, &frame, &instruction->operands[0], m_int(~value.integer));
            pc++;
            break;
        case X86_CQO:
            pc++;
            break;
        case X86_IDIV:
            ok = m_operand_get(ctx, &frame, &instruction->operands[0], &right);
            if (ok){
                if (right.integer == 0 || !frame.gp_defined[X86_RAX])
                    ok = 0;
                else {
                    int64_t dividend = frame.gp[X86_RAX];
                    frame.gp[X86_RAX] = dividend / right.integer;
                    frame.gp[X86_RDX] = dividend % right.integer;
                }
            }
            pc++;
            break;
        case X86_CVTTSD2SI:
            ok = m_operand_get(ctx, &frame, &instruction->operands[1], &value) &&
                 m_operand_set(ctx, &frame, &instruction->operands[0], m_int((int64_t)value.floating));
            pc++;
            break;
        case X86_CVTSI2SD:
            ok = m_operand_get(ctx, &frame, &instruction->operands[1], &value) &&
                 m_operand_set(ctx, &frame, &instruction->operands[0], m_float((double)value.integer));
            pc++;
            break;
        case X86_PUSH:
        case X86_POP:
        case X86_NOP:
            pc++;
            break;
        case X86_JMP:
            block_id = (size_t)instruction->operands[0].label_id;
            pc = 0;
            break;
        case X86_JE:
        case X86_JNE:
        case X86_JL:
        case X86_JLE:
        case X86_JG:
        case X86_JGE:
        case X86_JB:
        case X86_JBE:
        case X86_JA:
        case X86_JAE:
            if (m_condition(ctx, instruction->op)){
                block_id = (size_t)instruction->operands[0].label_id;
                pc = 0;
            } else {
                block_id++;
                pc = 0;
            }
            break;
        case X86_CALL:
            ok = m_call(ctx, &frame, instruction, depth, &value);
            if (ok && instruction->operand_count)
                ok = m_operand_set(ctx, &frame, &instruction->operands[0], value);
            pc++;
            break;
        case X86_RET:
            if (function->return_kind == MIR_VALUE_INT){
                if (!frame.gp_defined[X86_RAX])
                    ok = 0;
                else
                    *result = m_int(frame.gp[X86_RAX]);
            } else {
                if (!frame.xmm_defined[0])
                    ok = 0;
                else
                    *result = m_float(frame.xmm[0]);
            }
            returned = 1;
            break;
        default:
            ok = 0;
            break;
        }
    }
    if (ctx->top == &frame)
        ctx->top = frame.parent;
    free(frame.slots);
    free(frame.slot_defined);
    free(frame.spills);
    free(frame.spill_defined);
    return ok;
}
static double machine_eval(const X86MachineModule *module, const MirRegisterPool *pool){
    MCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.module = module;
    ctx.pool = pool;
    const X86MachineFunction *main_fn = NULL;
    for (size_t i = 0; i < module->function_count; i++){
        if (strcmp(module->functions[i].name, "main") == 0)
            main_fn = &module->functions[i];
    }
    assert(main_fn != NULL);
    MValue result;
    assert(m_execute(&ctx, main_fn, NULL, 0, 0, &result));
    return result.kind == MIR_VALUE_INT ? (double)result.integer : result.floating;
}
static MirModule *lower_mir(const char *source){
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Stmt *stmt = parser_parse_statement(&parser);
    assert(stmt != NULL);
    assert(parser.current.kind == TOKEN_EOF);
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    stmt_free(stmt);
    MirModule *mir = NULL;
    assert(mir_lower(module, &mir) == MIR_LOWER_OK);
    ir_module_free(module);
    return mir;
}
static X86MachineModule *select_from_mir(MirModule *mir, MirRegisterPool *pool, MirAllocation **allocation_out){
    MirAllocation *allocation = allocate_ok(mir, pool);
    MirAllocatedModule *allocated = NULL;
    assert(mir_rewrite_allocate(mir, pool, allocation, &allocated) == MIR_REWRITE_OK);
    X86MachineModule *machine = NULL;
    assert(x86_select_module(allocated, pool, &machine) == X86_SELECT_OK);
    assert(machine != NULL);
    assert(x86_machine_validate(machine, pool) == X86_MACHINE_OK);
    mir_allocated_free(allocated);
    if (allocation_out)
        *allocation_out = allocation;
    else
        mir_allocation_free(allocation);
    return machine;
}
static int machine_has_alloc_op(const X86MachineModule *module, int alloc_op){
    for (size_t f = 0; f < module->function_count; f++){
        for (size_t b = 0; b < module->functions[f].block_count; b++){
            for (size_t i = 0; i < module->functions[f].blocks[b].instruction_count; i++){
                if (module->functions[f].blocks[b].instructions[i].source_alloc_op == alloc_op)
                    return 1;
            }
        }
    }
    return 0;
}
static int machine_has_mnemonic(const X86MachineModule *module, X86Mnemonic op){
    for (size_t f = 0; f < module->function_count; f++){
        for (size_t b = 0; b < module->functions[f].block_count; b++){
            for (size_t i = 0; i < module->functions[f].blocks[b].instruction_count; i++){
                if (module->functions[f].blocks[b].instructions[i].op == op)
                    return 1;
            }
        }
    }
    return 0;
}
static MirModule *make_ops_module(void){
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *block = hand_block(function, 20);
    hand_instr(block, 0, MIR_CONST_INT, 0, -1, -1);
    block->instructions[0].int_value = 20;
    hand_instr(block, 1, MIR_CONST_INT, 1, -1, -1);
    block->instructions[1].int_value = 6;
    hand_instr(block, 2, MIR_DIV, 2, 0, 1);
    block->instructions[2].kind = MIR_VALUE_INT;
    hand_instr(block, 3, MIR_MUL, 3, 2, 1);
    block->instructions[3].kind = MIR_VALUE_INT;
    hand_instr(block, 4, MIR_NEG, 4, 3, -1);
    block->instructions[4].kind = MIR_VALUE_INT;
    hand_instr(block, 5, MIR_NOT, 5, 4, -1);
    block->instructions[5].kind = MIR_VALUE_INT;
    hand_instr(block, 6, MIR_AND, 6, 0, 1);
    block->instructions[6].kind = MIR_VALUE_INT;
    hand_instr(block, 7, MIR_OR, 7, 5, 1);
    block->instructions[7].kind = MIR_VALUE_INT;
    hand_instr(block, 8, MIR_CONST_FLOAT, 8, -1, -1);
    block->instructions[8].float_value = 2.5;
    hand_instr(block, 9, MIR_CONST_FLOAT, 9, -1, -1);
    block->instructions[9].float_value = 0.5;
    hand_instr(block, 10, MIR_DIV, 10, 8, 9);
    block->instructions[10].kind = MIR_VALUE_FLOAT;
    hand_instr(block, 11, MIR_FTOI, 11, 10, -1);
    hand_instr(block, 12, MIR_ITOF, 12, 11, -1);
    hand_instr(block, 13, MIR_POW, 13, 12, 9);
    block->instructions[13].kind = MIR_VALUE_FLOAT;
    hand_instr(block, 14, MIR_CMP, 14, 11, 0);
    block->instructions[14].binary_op = BINARY_LT;
    block->instructions[14].kind = MIR_VALUE_INT;
    hand_instr(block, 15, MIR_ADD, 15, 14, 11);
    block->instructions[15].kind = MIR_VALUE_INT;
    hand_instr(block, 16, MIR_SUB, 16, 0, 1);
    block->instructions[16].kind = MIR_VALUE_INT;
    hand_instr(block, 17, MIR_ADD, 17, 15, 16);
    block->instructions[17].kind = MIR_VALUE_INT;
    hand_instr(block, 18, MIR_MOV, 18, 17, -1);
    hand_instr(block, 19, MIR_RETURN, -1, 18, -1);
    hand_finalize(function);
    return module;
}
static void test_hand_ops_selection_and_evaluation(void){
    MirModule *mir = make_ops_module();
    double mir_result = 0.0;
    assert(mir_interpret(mir, &mir_result) == MIR_INTERPRETER_OK);
    assert(mir_result == 20.0);
    MirPhysicalRegister pool_regs[] = {
        {X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT}, {X86_R8, MIR_VALUE_INT}, {X86_R9, MIR_VALUE_INT},
        {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}, {X86_XMM3, MIR_VALUE_FLOAT}
    };
    MirRegisterPool pool = {pool_regs, 8};
    MirAllocation *allocation = NULL;
    X86MachineModule *machine = select_from_mir(mir, &pool, &allocation);
    assert(machine_eval(machine, &pool) == 20.0);
    assert(machine_has_mnemonic(machine, X86_IDIV));
    assert(machine_has_mnemonic(machine, X86_CQO));
    assert(machine_has_mnemonic(machine, X86_CVTTSD2SI));
    assert(machine_has_mnemonic(machine, X86_CVTSI2SD));
    assert(machine_has_mnemonic(machine, X86_UCOMISD) == 0);
    assert(machine_has_mnemonic(machine, X86_DIVSD));
    assert(machine_has_mnemonic(machine, X86_SETL));
    int pow_call = 0;
    for (size_t f = 0; f < machine->function_count; f++){
        for (size_t b = 0; b < machine->functions[f].block_count; b++){
            for (size_t i = 0; i < machine->functions[f].blocks[b].instruction_count; i++){
                const X86Instruction *instruction = &machine->functions[f].blocks[b].instructions[i];
                if (instruction->op == X86_CALL && instruction->is_helper && instruction->symbol && strcmp(instruction->symbol, "noll_pow") == 0)
                    pow_call = 1;
                if (instruction->op == X86_IDIV){
                    assert(instruction->implicit_count == 2);
                    assert(instruction->implicit_registers[0] == X86_RAX);
                    assert(instruction->implicit_registers[1] == X86_RDX);
                }
            }
        }
    }
    assert(pow_call);
    x86_machine_free(machine);
    mir_allocation_free(allocation);
    mir_module_free(mir);
}
static void check_lowered_selected(const char *source, double expected){
    MirModule *mir = lower_mir(source);
    MirPhysicalRegister pool_regs[] = {
        {X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT},
        {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}
    };
    MirRegisterPool pool = {pool_regs, 5};
    MirAllocation *allocation = NULL;
    X86MachineModule *machine = select_from_mir(mir, &pool, &allocation);
    double got = machine_eval(machine, &pool);
    assert(got == expected);
    x86_machine_free(machine);
    mir_allocation_free(allocation);
    mir_module_free(mir);
}
static void test_opcode_coverage_and_lowered_evaluation(void){
    check_lowered_selected("{ let x = 10; let y = 20; x + y * 2 }", 50);
    check_lowered_selected("{ let x = 1; { let x = 2 }; x }", 1);
    check_lowered_selected("{ let x = 5; if (x > 3) { x = 1 } else { x = 2 } x }", 1);
    check_lowered_selected("{ let i = 0; let acc = 0; while (i < 5) { acc = acc + i; i = i + 1 } acc }", 10);
    check_lowered_selected("{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(6) }", 720);
    check_lowered_selected("{ let c = 0; fn inc() { c = c + 1; return c } inc() + inc() + inc() }", 6);
    check_lowered_selected("{ pow(2, 10) + sqrt(49) }", 1031);
    check_lowered_selected("{ let c = (1 < 2) + 5; c }", 6);
    MirModule *ops = make_ops_module();
    MirPhysicalRegister ops_pool_regs[] = {
        {X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT}, {X86_R8, MIR_VALUE_INT}, {X86_R9, MIR_VALUE_INT},
        {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}, {X86_XMM3, MIR_VALUE_FLOAT}
    };
    MirRegisterPool ops_pool = {ops_pool_regs, 8};
    MirAllocation *ops_allocation = NULL;
    X86MachineModule *ops_machine = select_from_mir(ops, &ops_pool, &ops_allocation);
    MirModule *lowered = lower_mir("{ let x = 40; let y = 2; x + y }");
    MirPhysicalRegister small_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool small_pool = {small_regs, 4};
    MirAllocation *small_allocation = NULL;
    X86MachineModule *small_machine = select_from_mir(lowered, &small_pool, &small_allocation);
    MirModule *call_mir = lower_mir("{ fn inc(x) { return x + 1 } inc(41) }");
    MirAllocation *call_allocation = NULL;
    X86MachineModule *call_machine = select_from_mir(call_mir, &small_pool, &call_allocation);
    MirModule *branch_mir = lower_mir("{ let x = 5; if (x > 3) { x = 1 } else { x = 2 } x }");
    MirAllocation *branch_allocation = NULL;
    X86MachineModule *branch_machine = select_from_mir(branch_mir, &small_pool, &branch_allocation);
    static const int covered[] = {
        /* MIR_ALLOC_MOV is intentionally absent: move coalescing
         * may eliminate every MOV in these programs. */
        MIR_ALLOC_CONST_INT, MIR_ALLOC_CONST_FLOAT, MIR_ALLOC_LOAD, MIR_ALLOC_STORE,
        MIR_ALLOC_NEG, MIR_ALLOC_NOT, MIR_ALLOC_ADD, MIR_ALLOC_SUB, MIR_ALLOC_MUL, MIR_ALLOC_DIV,
        MIR_ALLOC_POW, MIR_ALLOC_CMP, MIR_ALLOC_AND, MIR_ALLOC_OR, MIR_ALLOC_FTOI, MIR_ALLOC_ITOF,
        MIR_ALLOC_CALL, MIR_ALLOC_JUMP, MIR_ALLOC_BRANCH, MIR_ALLOC_RETURN, MIR_ALLOC_RELOAD, MIR_ALLOC_SPILL_STORE
    };
    for (size_t i = 0; i < sizeof(covered) / sizeof(covered[0]); i++){
        assert(machine_has_alloc_op(ops_machine, covered[i]) || machine_has_alloc_op(small_machine, covered[i]) || machine_has_alloc_op(call_machine, covered[i]) || machine_has_alloc_op(branch_machine, covered[i]));
    }
    x86_machine_free(ops_machine);
    x86_machine_free(small_machine);
    x86_machine_free(call_machine);
    x86_machine_free(branch_machine);
    mir_allocation_free(ops_allocation);
    mir_allocation_free(small_allocation);
    mir_allocation_free(call_allocation);
    mir_allocation_free(branch_allocation);
    mir_module_free(ops);
    mir_module_free(lowered);
    mir_module_free(call_mir);
    mir_module_free(branch_mir);
}
static void test_immediate_and_division_conflict(void){
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *block = hand_block(function, 2);
    hand_instr(block, 0, MIR_CONST_INT, 0, -1, -1);
    block->instructions[0].int_value = 5000000000LL;
    hand_instr(block, 1, MIR_RETURN, -1, 0, -1);
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{X86_RCX, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 1};
    MirAllocation *allocation = NULL;
    X86MachineModule *machine = select_from_mir(module, &pool, &allocation);
    const X86Instruction *mov = &machine->functions[0].blocks[0].instructions[0];
    assert(mov->op == X86_MOV && mov->operand_count == 2);
    assert(mov->operands[1].kind == X86_OPERAND_IMMEDIATE);
    assert(mov->operands[1].immediate == 5000000000LL);
    assert(machine_eval(machine, &pool) == 5000000000.0);
    x86_machine_free(machine);
    mir_allocation_free(allocation);
    mir_module_free(module);
    module = hand_module(1);
    function = hand_function(module, 0, "main", MIR_VALUE_INT);
    block = hand_block(function, 6);
    hand_instr(block, 0, MIR_CONST_INT, 4, -1, -1);
    block->instructions[0].int_value = 99;
    hand_instr(block, 1, MIR_CONST_INT, 0, -1, -1);
    block->instructions[1].int_value = 20;
    hand_instr(block, 2, MIR_CONST_INT, 1, -1, -1);
    block->instructions[2].int_value = 6;
    hand_instr(block, 3, MIR_DIV, 2, 0, 1);
    block->instructions[3].kind = MIR_VALUE_INT;
    hand_instr(block, 4, MIR_ADD, 5, 2, 4);
    block->instructions[4].kind = MIR_VALUE_INT;
    hand_instr(block, 5, MIR_RETURN, -1, 5, -1);
    hand_finalize(function);
    MirPhysicalRegister conflict_regs[] = {{X86_RAX, MIR_VALUE_INT}, {X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}};
    MirRegisterPool conflict_pool = {conflict_regs, 3};
    allocation = allocate_ok(module, &conflict_pool);
    MirAllocatedModule *allocated = NULL;
    assert(mir_rewrite_allocate(module, &conflict_pool, allocation, &allocated) == MIR_REWRITE_OK);
    X86MachineModule *out = (X86MachineModule *)1;
    assert(x86_select_module(allocated, &conflict_pool, &out) == X86_SELECT_IMPLICIT_REGISTER_CONFLICT);
    assert(out == NULL);
    mir_allocated_free(allocated);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_invalid_operands_and_determinism(void){
    MirModule *mir = lower_mir("{\nlet x = 40\nx + 2 }");
    MirPhysicalRegister pool_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 3};
    MirAllocation *allocation = allocate_ok(mir, &pool);
    MirAllocatedModule *allocated = NULL;
    assert(mir_rewrite_allocate(mir, &pool, allocation, &allocated) == MIR_REWRITE_OK);
    X86MachineModule *out = (X86MachineModule *)1;
    assert(x86_select_module(NULL, &pool, &out) == X86_SELECT_INVALID_MODULE);
    assert(out == NULL);
    assert(x86_select_module(allocated, NULL, &out) == X86_SELECT_INVALID_POOL);
    for (size_t b = 0; b < allocated->functions[0].block_count; b++){
        for (size_t i = 0; i < allocated->functions[0].blocks[b].instruction_count; i++){
            MirAllocatedInstruction *instruction = &allocated->functions[0].blocks[b].instructions[i];
            if (instruction->op == MIR_ALLOC_ADD && instruction->source1.kind == MIR_OPERAND_REGISTER){
                int saved_physical = instruction->source1.physical_register;
                instruction->source1.physical_register = X86_RCX;
                X86MachineModule *bad = (X86MachineModule *)1;
                assert(x86_select_module(allocated, &pool, &bad) == X86_SELECT_INVALID_OPERAND);
                assert(bad == NULL);
                instruction->source1.physical_register = saved_physical;
            }
        }
    }
    X86MachineModule *first = NULL;
    X86MachineModule *second = NULL;
    assert(x86_select_module(allocated, &pool, &first) == X86_SELECT_OK);
    assert(x86_select_module(allocated, &pool, &second) == X86_SELECT_OK);
    size_t first_count = 0;
    size_t second_count = 0;
    for (size_t b = 0; b < first->functions[0].block_count; b++)
        first_count += first->functions[0].blocks[b].instruction_count;
    for (size_t b = 0; b < second->functions[0].block_count; b++)
        second_count += second->functions[0].blocks[b].instruction_count;
    assert(first_count == second_count && first_count > 0);
    int saw_line2 = 0;
    for (size_t b = 0; b < first->functions[0].block_count; b++){
        for (size_t i = 0; i < first->functions[0].blocks[b].instruction_count; i++){
            if (first->functions[0].blocks[b].instructions[i].line == 2)
                saw_line2 = 1;
        }
    }
    assert(saw_line2);
    x86_machine_free(first);
    x86_machine_free(second);
    mir_allocated_free(allocated);
    mir_allocation_free(allocation);
    mir_module_free(mir);
}
static int machine_has_scaled_operand(const X86MachineModule *module, int scale){
    for (size_t f = 0; f < module->function_count; f++){
        for (size_t b = 0; b < module->functions[f].block_count; b++){
            for (size_t i = 0; i < module->functions[f].blocks[b].instruction_count; i++){
                const X86Instruction *instruction = &module->functions[f].blocks[b].instructions[i];
                for (size_t o = 0; o < instruction->operand_count; o++){
                    const X86Operand *operand = &instruction->operands[o];
                    if (operand->kind == X86_OPERAND_MEMORY && operand->index >= 0 && operand->scale == scale)
                        return 1;
                }
            }
        }
    }
    return 0;
}
static void test_mov_selection_and_scaled_addressing(void){
    /* A move whose source stays live after the copy cannot be
     * coalesced away, so the selector must emit it. */
    MirModule *mir = hand_module(1);
    MirFunction *function = hand_function(mir, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *block = hand_block(function, 5);
    hand_instr(block, 0, MIR_CONST_INT, 0, -1, -1);
    block->instructions[0].int_value = 40;
    block->instructions[0].kind = MIR_VALUE_INT;
    hand_instr(block, 1, MIR_MOV, 1, 0, -1);
    block->instructions[1].kind = MIR_VALUE_INT;
    hand_instr(block, 2, MIR_CONST_INT, 0, -1, -1);
    block->instructions[2].int_value = 2;
    block->instructions[2].kind = MIR_VALUE_INT;
    hand_instr(block, 3, MIR_ADD, 2, 1, 0);
    block->instructions[3].kind = MIR_VALUE_INT;
    hand_instr(block, 4, MIR_RETURN, -1, 2, -1);
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 3};
    MirAllocation *allocation = NULL;
    X86MachineModule *machine = select_from_mir(mir, &pool, &allocation);
    assert(machine_has_alloc_op(machine, MIR_ALLOC_MOV));
    x86_machine_free(machine);
    mir_allocation_free(allocation);
    mir_module_free(mir);
    /* Array indexing folds base + index*8 into the memory operand. */
    /* Execution of the scaled form is covered by the native
     * driver array tests; the selection emulator has no LEA. */
    MirModule *array_mir = lower_mir("{ let a: [i64; 4] = [10, 20, 30, 40]; let s: i64 = 0; let i: i64 = 0; while (i < 4) { s = s + a[i]; i = i + 1 } s }");
    assert(mir_ssa_build(array_mir) == MIR_SSA_OK);
    assert(mir_ssa_eliminate_phis(array_mir) == MIR_SSA_OK);
    assert(mir_promote_locals(array_mir) == MIR_REWRITE_OK);
    MirPhysicalRegister small_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT}, {X86_R8, MIR_VALUE_INT}, {X86_R9, MIR_VALUE_INT}, {X86_RBX, MIR_VALUE_INT}, {X86_R12, MIR_VALUE_INT}, {X86_R13, MIR_VALUE_INT}, {X86_R14, MIR_VALUE_INT}, {X86_R15, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool small_pool = {small_regs, 12};
    MirAllocation *array_allocation = NULL;
    X86MachineModule *array_machine = select_from_mir(array_mir, &small_pool, &array_allocation);
    assert(machine_has_scaled_operand(array_machine, 8));
    x86_machine_free(array_machine);
    mir_allocation_free(array_allocation);
    mir_module_free(array_mir);
}
static void test_typed_branch_fusion(void){
    MirPhysicalRegister pool_regs[] = {
        {X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT},
        {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}
    };
    MirRegisterPool pool = {pool_regs, 5};
    /* While condition fuses: no SETcc materialization, no TEST. */
    MirModule *mir = lower_mir("{ let i: i64 = 0; let s: i64 = 0; while (i < 10) { s = s + i; i = i + 1 } to_f64(s) }");
    MirAllocation *allocation = NULL;
    X86MachineModule *machine = select_from_mir(mir, &pool, &allocation);
    assert(machine_eval(machine, &pool) == 45);
    assert(!machine_has_mnemonic(machine, X86_SETL));
    assert(!machine_has_mnemonic(machine, X86_TEST));
    x86_machine_free(machine);
    mir_allocation_free(allocation);
    mir_module_free(mir);
    /* Negated comparison loop condition evaluates correctly. */
    mir = lower_mir("{ let i: i64 = 0; let s: i64 = 0; while (!(i >= 10)) { s = s + i; i = i + 1 } to_f64(s) }");
    allocation = NULL;
    machine = select_from_mir(mir, &pool, &allocation);
    assert(machine_eval(machine, &pool) == 45);
    x86_machine_free(machine);
    mir_allocation_free(allocation);
    mir_module_free(mir);
    /* A comparison result with multiple uses must materialize. */
    mir = lower_mir("{ let i: i64 = 0; let s: i64 = 0; while (i < 10) { let b: bool = i < 5; if (b) { s = s + 1 } if (b) { s = s + 10 } i = i + 1 } to_f64(s) }");
    allocation = NULL;
    machine = select_from_mir(mir, &pool, &allocation);
    assert(machine_eval(machine, &pool) == 55);
    assert(machine_has_mnemonic(machine, X86_SETL));
    x86_machine_free(machine);
    mir_allocation_free(allocation);
    mir_module_free(mir);
}
static int machine_has_displaced_operand(const X86MachineModule *module, int64_t displacement){
    for (size_t f = 0; f < module->function_count; f++){
        for (size_t b = 0; b < module->functions[f].block_count; b++){
            for (size_t i = 0; i < module->functions[f].blocks[b].instruction_count; i++){
                const X86Instruction *instruction = &module->functions[f].blocks[b].instructions[i];
                for (size_t o = 0; o < instruction->operand_count; o++){
                    const X86Operand *operand = &instruction->operands[o];
                    if (operand->kind == X86_OPERAND_MEMORY && operand->index < 0 &&
                        operand->slot_kind == X86_SLOT_NONE && operand->displacement == displacement)
                        return 1;
                }
            }
        }
    }
    return 0;
}
static void test_const_offset_folding(void){
    /* Field accesses p.b/p.c/p.d fold ADD(const) into displacement. */
    MirModule *mir = lower_mir("{ struct P { a: i64, b: i64, c: i64, d: i64 } fn bump(p: *P, n: i64) -> i64 { let i: i64 = 0; while (i < n) { p.a = p.a + p.b; p.b = p.b + p.c; p.c = p.c + p.d; p.d = p.d + 1; i = i + 1; } return p.a + p.b + p.c + p.d; } fn main() -> i32 { let p: P = P { a: 1, b: 2, c: 3, d: 4 }; print(to_f64(bump(&p, 100))); return 0; } }");
    MirPhysicalRegister pool_regs[] = {
        {X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT}, {X86_R8, MIR_VALUE_INT}, {X86_R9, MIR_VALUE_INT},
        {X86_RBX, MIR_VALUE_INT}, {X86_R12, MIR_VALUE_INT}, {X86_R13, MIR_VALUE_INT}, {X86_R14, MIR_VALUE_INT}, {X86_R15, MIR_VALUE_INT},
        {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}
    };
    MirRegisterPool pool = {pool_regs, 12};
    MirAllocation *allocation = NULL;
    X86MachineModule *machine = select_from_mir(mir, &pool, &allocation);
    assert(machine_has_displaced_operand(machine, 8));
    assert(machine_has_displaced_operand(machine, 16));
    x86_machine_free(machine);
    mir_allocation_free(allocation);
    mir_module_free(mir);
}
int main(void){
    test_hand_ops_selection_and_evaluation();
    test_mov_selection_and_scaled_addressing();
    test_opcode_coverage_and_lowered_evaluation();
    test_immediate_and_division_conflict();
    test_typed_branch_fusion();
    test_const_offset_folding();
    test_invalid_operands_and_determinism();
    puts("x86 selection tests passed");
    return 0;
}
