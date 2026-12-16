/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "x86_frame.h"
static int compare_ints(const void *a, const void *b){
    int left = *(const int *)a;
    int right = *(const int *)b;
    return (left > right) - (left < right);
}
static int align_down_checked(int64_t value, int64_t alignment, int64_t *out){
    int64_t remainder = value % alignment;
    if (remainder == 0){
        *out = value;
        return 1;
    }
    int64_t positive_rem = remainder < 0 ? remainder + alignment : remainder;
    /* value is negative in frame layout; positive_rem in (0, alignment) */
    if (value < INT64_MIN + positive_rem)
        return 0;
    *out = value - positive_rem;
    return 1;
}
X86FrameStatus x86_frame_layout(int function_id, const X86FrameSlotInput *slots, size_t slot_count, const X86Reg *saved_registers, size_t saved_count, int stack_alignment, X86StackFrame **out_frame){
    if (out_frame)
        *out_frame = NULL;
    if (!out_frame || function_id < 0)
        return X86_FRAME_INVALID_FRAME;
    if (stack_alignment != 16)
        return X86_FRAME_INVALID_FRAME;
    if (slot_count && !slots)
        return X86_FRAME_INVALID_FRAME;
    if (saved_count && !saved_registers)
        return X86_FRAME_INVALID_FRAME;
    for (size_t i = 0; i < saved_count; i++){
        const X86RegisterInfo *info = x86_register_info(saved_registers[i]);
        if (!info || !info->callee_saved || info->reg_class != X86_CLASS_GP || saved_registers[i] == X86_RBP)
            return X86_FRAME_INVALID_FRAME;
        for (size_t j = 0; j < i; j++){
            if (saved_registers[j] == saved_registers[i])
                return X86_FRAME_INVALID_FRAME;
        }
    }
    for (size_t i = 0; i < slot_count; i++){
        const X86FrameSlotInput *slot = &slots[i];
        if (slot->slot_kind == X86_SLOT_NONE || slot->slot_id < 0 || slot->width_bytes <= 0 ||
            slot->alignment <= 0 || (slot->alignment & (slot->alignment - 1)) != 0 ||
            (slot->value_kind != MIR_VALUE_INT && slot->value_kind != MIR_VALUE_FLOAT && slot->value_kind != MIR_VALUE_BOOL))
            return X86_FRAME_INVALID_FRAME;
        for (size_t j = 0; j < i; j++){
            if (slots[j].slot_kind == slot->slot_kind && slots[j].slot_id == slot->slot_id)
                return X86_FRAME_INVALID_FRAME;
        }
    }
    if (saved_count > (size_t)INT64_MAX / 8 - 1)
        return X86_FRAME_OVERFLOW;
    X86StackFrame *frame = calloc(1, sizeof(*frame));
    if (!frame)
        return X86_FRAME_OUT_OF_MEMORY;
    frame->function_id = function_id;
    frame->stack_alignment = stack_alignment;
    frame->saved_count = saved_count;
    if (saved_count){
        frame->saved_registers = malloc(saved_count * sizeof(*frame->saved_registers));
        if (!frame->saved_registers){
            free(frame);
            return X86_FRAME_OUT_OF_MEMORY;
        }
        memcpy(frame->saved_registers, saved_registers, saved_count * sizeof(*frame->saved_registers));
    }
    if (slot_count){
        frame->slots = calloc(slot_count, sizeof(*frame->slots));
        if (!frame->slots){
            free(frame->saved_registers);
            free(frame);
            return X86_FRAME_OUT_OF_MEMORY;
        }
        frame->slot_count = slot_count;
    }
    int64_t cursor = -(int64_t)(saved_count + 1) * 8;
    frame->static_link_offset = cursor;
    for (size_t i = 0; i < slot_count; i++){
        int64_t width = slots[i].width_bytes;
        if (cursor < INT64_MIN + width){
            x86_frame_free(frame);
            return X86_FRAME_OVERFLOW;
        }
        int64_t aligned;
        if (!align_down_checked(cursor - width, slots[i].alignment, &aligned)){
            x86_frame_free(frame);
            return X86_FRAME_OVERFLOW;
        }
        frame->slots[i].slot_kind = slots[i].slot_kind;
        frame->slots[i].slot_id = slots[i].slot_id;
        frame->slots[i].offset = aligned;
        frame->slots[i].width_bytes = slots[i].width_bytes;
        frame->slots[i].alignment = slots[i].alignment;
        frame->slots[i].value_kind = slots[i].value_kind;
        cursor = aligned;
    }
    int64_t slots_bytes = -(cursor) - (int64_t)(saved_count + 1) * 8;
    int64_t pushed = (int64_t)(saved_count + 1) * 8;
    if (slots_bytes > INT64_MAX - pushed - 24){
        x86_frame_free(frame);
        return X86_FRAME_OVERFLOW;
    }
    /* The subtraction must also skip the eight bytes below the saved
     * area so rsp lands at the bottom of the lowest local slot;
     * total_size % 16 == 8 leaves rsp 16-byte aligned in the body
     * (entry rsp is 8 mod 16). */
    int64_t total_before_pad = pushed + slots_bytes + 8;
    int64_t padding = (8 - (total_before_pad % 16) + 16) % 16;
    frame->local_size = slots_bytes + padding + 8;
    frame->total_size = pushed + frame->local_size;
    *out_frame = frame;
    return X86_FRAME_OK;
}
typedef struct {
    X86FrameSlotInput *inputs;
    size_t count;
    size_t capacity;
} SlotInputs;
static X86FrameStatus slot_inputs_push(SlotInputs *list, int kind, int id, int width, int alignment, MirValueKind value_kind){
    for (size_t i = 0; i < list->count; i++){
        if (list->inputs[i].slot_kind == kind && list->inputs[i].slot_id == id)
            return X86_FRAME_OK;
    }
    if (list->count == list->capacity){
        size_t next_capacity = list->capacity ? list->capacity * 2 : 16;
        if (next_capacity < list->capacity || next_capacity > SIZE_MAX / sizeof(*list->inputs))
            return X86_FRAME_OUT_OF_MEMORY;
        X86FrameSlotInput *next = realloc(list->inputs, next_capacity * sizeof(*next));
        if (!next)
            return X86_FRAME_OUT_OF_MEMORY;
        list->inputs = next;
        list->capacity = next_capacity;
    }
    list->inputs[list->count++] = (X86FrameSlotInput){kind, id, width, alignment, value_kind};
    return X86_FRAME_OK;
}
static void note_operand_slots(const X86Operand *operand, SlotInputs *list, X86FrameStatus *status){
    if (operand->kind != X86_OPERAND_MEMORY || operand->slot_kind == X86_SLOT_NONE || operand->slot_kind == X86_SLOT_LOCAL)
        return;
    if (operand->slot_id < 0)
        return;
    *status = slot_inputs_push(list, operand->slot_kind, operand->slot_id, 8, 8, operand->value_kind);
}
static X86FrameStatus collect_frame_inputs(const X86MachineFunction *function, SlotInputs *list, X86Reg **saved_out, size_t *saved_count_out){
    memset(list, 0, sizeof(*list));
    *saved_out = NULL;
    *saved_count_out = 0;
    X86FrameStatus status = X86_FRAME_OK;
    for (size_t i = 0; i < function->slot_count && status == X86_FRAME_OK; i++){
        int width = function->slots[i].array_length ? (int)(function->slots[i].array_length * 8) : 8;
        status = slot_inputs_push(list, X86_SLOT_LOCAL, function->slots[i].slot_id, width, 8, function->slots[i].kind);
    }
    unsigned char callee_used[16];
    memset(callee_used, 0, sizeof(callee_used));
    for (size_t p = 0; p < function->parameter_count && status == X86_FRAME_OK; p++){
        note_operand_slots(&function->parameters[p].location, list, &status);
        const X86RegisterInfo *info = function->parameters[p].location.kind == X86_OPERAND_REGISTER ? x86_register_info(function->parameters[p].location.reg) : NULL;
        if (info && info->callee_saved && info->reg_class == X86_CLASS_GP && function->parameters[p].location.reg != X86_RBP)
            callee_used[function->parameters[p].location.reg] = 1;
    }
    int *spill_ids = NULL;
    MirValueKind *spill_kinds = NULL;
    size_t spill_count = 0;
    size_t spill_capacity = 0;
    int *temp_ids = NULL;
    MirValueKind *temp_kinds = NULL;
    size_t temp_count = 0;
    size_t temp_capacity = 0;
    for (size_t b = 0; b < function->block_count && status == X86_FRAME_OK; b++){
        for (size_t i = 0; i < function->blocks[b].instruction_count && status == X86_FRAME_OK; i++){
            const X86Instruction *instruction = &function->blocks[b].instructions[i];
            const X86Operand *operands[3] = {&instruction->operands[0], &instruction->operands[1], &instruction->operands[2]};
            for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
                const X86Operand *operand = operands[o];
                if (operand->kind == X86_OPERAND_REGISTER){
                    const X86RegisterInfo *info = x86_register_info(operand->reg);
                    if (info && info->callee_saved && info->reg_class == X86_CLASS_GP && operand->reg != X86_RBP && operand->reg < 16)
                        callee_used[operand->reg] = 1;
                }
                if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind == X86_SLOT_SPILL && operand->slot_id >= 0){
                    int found = 0;
                    for (size_t s = 0; s < spill_count; s++) found |= spill_ids[s] == operand->slot_id;
                    if (!found){
                        if (spill_count == spill_capacity){
                            size_t next_capacity = spill_capacity ? spill_capacity * 2 : 8;
                            int *next = realloc(spill_ids, next_capacity * sizeof(*next));
                            MirValueKind *next_kinds = realloc(spill_kinds, next_capacity * sizeof(*next_kinds));
                            if (!next || !next_kinds){ free(next); free(next_kinds); status = X86_FRAME_OUT_OF_MEMORY; break; }
                            spill_ids = next;
                            spill_kinds = next_kinds;
                            spill_capacity = next_capacity;
                        }
                        spill_ids[spill_count] = operand->slot_id;
                        spill_kinds[spill_count] = operand->value_kind;
                        spill_count++;
                    }
                }
                if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind == X86_SLOT_TEMP && operand->slot_id >= 0){
                    int found = 0;
                    for (size_t s = 0; s < temp_count; s++) found |= temp_ids[s] == operand->slot_id;
                    if (!found){
                        if (temp_count == temp_capacity){
                            size_t next_capacity = temp_capacity ? temp_capacity * 2 : 8;
                            int *next = realloc(temp_ids, next_capacity * sizeof(*next));
                            MirValueKind *next_kinds = realloc(temp_kinds, next_capacity * sizeof(*next_kinds));
                            if (!next || !next_kinds){ free(next); free(next_kinds); status = X86_FRAME_OUT_OF_MEMORY; break; }
                            temp_ids = next;
                            temp_kinds = next_kinds;
                            temp_capacity = next_capacity;
                        }
                        temp_ids[temp_count] = operand->slot_id;
                        temp_kinds[temp_count] = operand->value_kind;
                        temp_count++;
                    }
                }
            }
            for (size_t ic = 0; ic < instruction->implicit_count; ic++){
                const X86RegisterInfo *info = x86_register_info(instruction->implicit_registers[ic]);
                if (info && info->callee_saved && info->reg_class == X86_CLASS_GP && instruction->implicit_registers[ic] != X86_RBP && instruction->implicit_registers[ic] < 16)
                    callee_used[instruction->implicit_registers[ic]] = 1;
            }
            for (size_t a = 0; a < instruction->argument_count && status == X86_FRAME_OK; a++){
                const X86Operand *operand = &instruction->arguments[a];
                if (operand->kind == X86_OPERAND_REGISTER){
                    const X86RegisterInfo *info = x86_register_info(operand->reg);
                    if (info && info->callee_saved && info->reg_class == X86_CLASS_GP && operand->reg != X86_RBP && operand->reg < 16)
                        callee_used[operand->reg] = 1;
                }
                note_operand_slots(operand, list, &status);
            }
        }
    }
    if (status == X86_FRAME_OK){
        if (spill_count > 1)
            qsort(spill_ids, spill_count, sizeof(*spill_ids), compare_ints);
        for (size_t i = 0; i < spill_count && status == X86_FRAME_OK; i++)
            status = slot_inputs_push(list, X86_SLOT_SPILL, spill_ids[i], 8, 8, spill_kinds[i]);
        if (temp_count > 1)
            qsort(temp_ids, temp_count, sizeof(*temp_ids), compare_ints);
        for (size_t i = 0; i < temp_count && status == X86_FRAME_OK; i++)
            status = slot_inputs_push(list, X86_SLOT_TEMP, temp_ids[i], 8, 8, temp_kinds[i]);
    }
    free(spill_ids);
    free(spill_kinds);
    free(temp_ids);
    free(temp_kinds);
    if (status != X86_FRAME_OK){
        free(list->inputs);
        list->inputs = NULL;
        list->count = 0;
        list->capacity = 0;
        return status;
    }
    size_t saved = 0;
    for (size_t r = 0; r < 16; r++){
        if (callee_used[r])
            saved++;
    }
    if (saved){
        X86Reg *regs = malloc(saved * sizeof(*regs));
        if (!regs){
            free(list->inputs);
            return X86_FRAME_OUT_OF_MEMORY;
        }
        size_t next = 0;
        for (size_t r = 0; r < 16; r++){
            if (callee_used[r])
                regs[next++] = (X86Reg)r;
        }
        *saved_out = regs;
        *saved_count_out = saved;
    }
    return X86_FRAME_OK;
}
static const X86StackSlot *find_frame_slot(const X86StackFrame *frame, int kind, int id){
    for (size_t i = 0; i < frame->slot_count; i++){
        if (frame->slots[i].slot_kind == kind && frame->slots[i].slot_id == id)
            return &frame->slots[i];
    }
    return NULL;
}
static X86Instruction frame_instruction(X86Mnemonic op, X86Reg reg){
    X86Instruction instruction;
    memset(&instruction, 0, sizeof(instruction));
    instruction.op = op;
    instruction.function_id = -1;
    instruction.source_virtual_register = -1;
    instruction.source_alloc_op = -1;
    for (size_t i = 0; i < 3; i++){
        instruction.operands[i].reg = (X86Reg)-1;
        instruction.operands[i].base = (X86Reg)-1;
        instruction.operands[i].index = (X86Reg)-1;
        instruction.operands[i].label_id = -1;
        instruction.operands[i].slot_id = -1;
        instruction.operands[i].virtual_register = -1;
    }
    if (reg >= 0){
        instruction.operands[0].kind = X86_OPERAND_REGISTER;
        instruction.operands[0].reg = reg;
        instruction.operands[0].width_bits = 64;
        instruction.operands[0].value_kind = MIR_VALUE_INT;
        instruction.operand_count = 1;
    }
    instruction.width_bits = 64;
    return instruction;
}
static X86Instruction frame_imm_instruction(X86Mnemonic op, int64_t immediate){
    X86Instruction instruction = frame_instruction(op, (X86Reg)-1);
    instruction.operands[0].kind = X86_OPERAND_REGISTER;
    instruction.operands[0].reg = X86_RSP;
    instruction.operands[0].width_bits = 64;
    instruction.operands[0].value_kind = MIR_VALUE_INT;
    instruction.operands[1].kind = X86_OPERAND_IMMEDIATE;
    instruction.operands[1].reg = (X86Reg)-1;
    instruction.operands[1].base = (X86Reg)-1;
    instruction.operands[1].index = (X86Reg)-1;
    instruction.operands[1].width_bits = 64;
    instruction.operands[1].immediate = immediate;
    instruction.operands[1].virtual_register = -1;
    instruction.operands[1].value_kind = MIR_VALUE_INT;
    instruction.operand_count = 2;
    return instruction;
}
static X86FrameStatus apply_function(X86MachineFunction *function){
    if (function->frame)
        return X86_FRAME_INVALID_FRAME;
    SlotInputs inputs;
    X86Reg *saved = NULL;
    size_t saved_count = 0;
    X86FrameStatus status = collect_frame_inputs(function, &inputs, &saved, &saved_count);
    if (status != X86_FRAME_OK)
        return status;
    for (size_t i = 0; i < inputs.count; i++){
        /* spill/temp kinds collected above need their real value kind;
         * local slots already carry theirs. Spill slots created from
         * memory operands keep the width of the first operand seen,
         * refined below from the actual instruction operands. */
        (void)i;
    }
    X86StackFrame *frame = NULL;
    status = x86_frame_layout(function->id, inputs.inputs, inputs.count, saved, saved_count, 16, &frame);
    free(inputs.inputs);
    free(saved);
    if (status != X86_FRAME_OK)
        return status;
    if (frame->local_size > INT32_MAX){
        x86_frame_free(frame);
        return X86_FRAME_OVERFLOW;
    }
    function->frame = frame;
    if (!function->capture_count && function->parameter_count <= 6){
        int omit = 1;
        for (size_t p = 0; p < function->parameter_count && omit; p++){
            const X86Operand *operand = &function->parameters[p].location;
            if (operand->kind == X86_OPERAND_MEMORY && operand->base == X86_RBP)
                omit = 0;
        }
        for (size_t b = 0; b < function->block_count && omit; b++){
            const X86BasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count && omit; i++){
                const X86Instruction *instruction = &block->instructions[i];
                if (instruction->op == X86_CALL)
                    omit = 0;
                for (size_t o = 0; o < instruction->operand_count && o < 3 && omit; o++){
                    const X86Operand *operand = &instruction->operands[o];
                    if (operand->kind == X86_OPERAND_MEMORY && operand->base == X86_RBP)
                        omit = 0;
                }
                for (size_t a = 0; a < instruction->argument_count && omit; a++){
                    const X86Operand *operand = &instruction->arguments[a];
                    if (operand->kind == X86_OPERAND_MEMORY && operand->base == X86_RBP)
                        omit = 0;
                }
            }
        }
        if (omit){
            frame->omit_frame_pointer = 1;
            frame->local_size = 0;
            frame->total_size = (int64_t)saved_count * 8;
        }
    }
    for (size_t p = 0; p < function->parameter_count && status == X86_FRAME_OK; p++){
        X86Operand *operand = &function->parameters[p].location;
        if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind != X86_SLOT_NONE){
            const X86StackSlot *slot = find_frame_slot(frame, operand->slot_kind, operand->slot_id);
            if (!slot)
                status = X86_FRAME_INVALID_FRAME;
            else
                operand->displacement = slot->offset;
        }
    }
    for (size_t b = 0; b < function->block_count && status == X86_FRAME_OK; b++){
        X86BasicBlock *block = &function->blocks[b];
        size_t ret_count = 0;
        for (size_t i = 0; i < block->instruction_count; i++){
            if (block->instructions[i].op == X86_RET)
                ret_count++;
            for (size_t o = 0; o < block->instructions[i].operand_count && o < 3; o++){
                X86Operand *operand = &block->instructions[i].operands[o];
                if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind != X86_SLOT_NONE){
                    const X86StackSlot *slot = find_frame_slot(frame, operand->slot_kind, operand->slot_id);
                    if (!slot)
                        status = X86_FRAME_INVALID_FRAME;
                    else
                        operand->displacement = slot->offset;
                }
            }
            for (size_t a = 0; a < block->instructions[i].argument_count; a++){
                X86Operand *operand = &block->instructions[i].arguments[a];
                if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind != X86_SLOT_NONE){
                    const X86StackSlot *slot = find_frame_slot(frame, operand->slot_kind, operand->slot_id);
                    if (!slot)
                        status = X86_FRAME_INVALID_FRAME;
                    else
                        operand->displacement = slot->offset;
                }
            }
        }
        if (status != X86_FRAME_OK || !ret_count)
            continue;
        size_t epilogue_count = saved_count + (frame->omit_frame_pointer ? 0 : 1) + (frame->local_size > 0 ? 1 : 0);
        if (ret_count > SIZE_MAX / epilogue_count){
            status = X86_FRAME_OVERFLOW;
            break;
        }
        size_t new_count = block->instruction_count + ret_count * epilogue_count;
        if (new_count > SIZE_MAX / sizeof(*block->instructions)){
            status = X86_FRAME_OVERFLOW;
            break;
        }
        X86Instruction *next = malloc(new_count * sizeof(*next));
        if (!next){
            status = X86_FRAME_OUT_OF_MEMORY;
            break;
        }
        size_t out_index = 0;
        for (size_t i = 0; i < block->instruction_count; i++){
            if (block->instructions[i].op == X86_RET){
                if (frame->local_size > 0)
                    next[out_index++] = frame_imm_instruction(X86_ADD, frame->local_size);
                for (size_t s = saved_count; s > 0; s--)
                    next[out_index++] = frame_instruction(X86_POP, frame->saved_registers[s - 1]);
                if (!frame->omit_frame_pointer)
                    next[out_index++] = frame_instruction(X86_POP, X86_RBP);
            }
            next[out_index++] = block->instructions[i];
        }
        free(block->instructions);
        block->instructions = next;
        block->instruction_count = new_count;
    }
    if (status == X86_FRAME_OK && function->block_count){
        X86BasicBlock *block = &function->blocks[0];
        size_t prologue_count = (frame->omit_frame_pointer ? saved_count : 2 + saved_count + (frame->local_size > 0 ? 1 : 0));
        size_t new_count = block->instruction_count + prologue_count;
        if (new_count < block->instruction_count || new_count > SIZE_MAX / sizeof(*block->instructions))
            return X86_FRAME_OVERFLOW;
        X86Instruction *next = malloc(new_count * sizeof(*next));
        if (!next)
            return X86_FRAME_OUT_OF_MEMORY;
        size_t out_index = 0;
        if (!frame->omit_frame_pointer){
        next[out_index++] = frame_instruction(X86_PUSH, X86_RBP);
        {
            X86Instruction mov = frame_instruction(X86_MOV, (X86Reg)-1);
            mov.operands[0].kind = X86_OPERAND_REGISTER;
            mov.operands[0].reg = X86_RBP;
            mov.operands[0].width_bits = 64;
            mov.operands[0].value_kind = MIR_VALUE_INT;
            mov.operands[1].kind = X86_OPERAND_REGISTER;
            mov.operands[1].reg = X86_RSP;
            mov.operands[1].width_bits = 64;
            mov.operands[1].value_kind = MIR_VALUE_INT;
            mov.operand_count = 2;
            next[out_index++] = mov;
        }
        }
        for (size_t s = 0; s < saved_count; s++)
            next[out_index++] = frame_instruction(X86_PUSH, frame->saved_registers[s]);
        if (frame->local_size > 0)
            next[out_index++] = frame_imm_instruction(X86_SUB, frame->local_size);
        memcpy(next + out_index, block->instructions, block->instruction_count * sizeof(*next));
        free(block->instructions);
        block->instructions = next;
        block->instruction_count = new_count;
    }
    if (status == X86_FRAME_OK){
        size_t position = 0;
        for (size_t b = 0; b < function->block_count; b++){
            function->blocks[b].start_index = position;
            position += function->blocks[b].instruction_count;
            function->blocks[b].end_index = position;
        }
    }
    return status;
}
X86FrameStatus x86_frame_apply(X86MachineModule *module){
    if (!module)
        return X86_FRAME_INVALID_MODULE;
    if (module->function_count && !module->functions)
        return X86_FRAME_INVALID_MODULE;
    for (size_t f = 0; f < module->function_count; f++){
        X86FrameStatus status = apply_function(&module->functions[f]);
        if (status != X86_FRAME_OK)
            return status;
    }
    X86MachineStatus validated = x86_machine_validate(module, NULL);
    if (validated == X86_MACHINE_OUT_OF_MEMORY)
        return X86_FRAME_OUT_OF_MEMORY;
    if (validated != X86_MACHINE_OK)
        return X86_FRAME_INVALID_MIR;
    return X86_FRAME_OK;
}
static int reg_operand_is(const X86Instruction *instruction, X86Reg reg){
    return instruction->operand_count >= 1 && instruction->operands[0].kind == X86_OPERAND_REGISTER && instruction->operands[0].reg == reg;
}
X86FrameStatus x86_frame_validate(const X86MachineModule *module){
    if (!module)
        return X86_FRAME_INVALID_MODULE;
    if (module->function_count && !module->functions)
        return X86_FRAME_INVALID_MODULE;
    for (size_t f = 0; f < module->function_count; f++){
        const X86MachineFunction *function = &module->functions[f];
        const X86StackFrame *frame = function->frame;
        if (!frame || frame->function_id != function->id || frame->stack_alignment != 16)
            return X86_FRAME_INVALID_FRAME;
        if (frame->static_link_offset != -(int64_t)(frame->saved_count + 1) * 8)
            return X86_FRAME_INVALID_FRAME;
        if (frame->omit_frame_pointer){
            if (frame->local_size != 0 || frame->total_size != (int64_t)frame->saved_count * 8)
                return X86_FRAME_INVALID_FRAME;
        } else {
            if (frame->local_size < 0 || frame->total_size < 0 || frame->total_size % 16 != 8)
                return X86_FRAME_INVALID_FRAME;
            if (frame->total_size != frame->local_size + (int64_t)(frame->saved_count + 1) * 8)
                return X86_FRAME_INVALID_FRAME;
        }
        int64_t saved_boundary = -(int64_t)(frame->saved_count + 1) * 8;
        for (size_t i = 0; i < frame->slot_count; i++){
            const X86StackSlot *slot = &frame->slots[i];
            if (slot->width_bytes <= 0 || slot->alignment <= 0 || (slot->alignment & (slot->alignment - 1)) != 0)
                return X86_FRAME_INVALID_FRAME;
            if (slot->offset >= 0 || slot->offset % slot->alignment != 0)
                return X86_FRAME_INVALID_FRAME;
            if (slot->offset + slot->width_bytes > saved_boundary)
                return X86_FRAME_INVALID_FRAME;
            for (size_t j = 0; j < i; j++){
                const X86StackSlot *other = &frame->slots[j];
                if (other->slot_kind == slot->slot_kind && other->slot_id == slot->slot_id)
                    return X86_FRAME_INVALID_FRAME;
                if (slot->offset < other->offset + other->width_bytes && other->offset < slot->offset + slot->width_bytes)
                    return X86_FRAME_INVALID_FRAME;
            }
        }
        for (size_t s = 0; s < frame->saved_count; s++){
            const X86RegisterInfo *info = x86_register_info(frame->saved_registers[s]);
            if (!info || !info->callee_saved || info->reg_class != X86_CLASS_GP || frame->saved_registers[s] == X86_RBP)
                return X86_FRAME_INVALID_FRAME;
            for (size_t o = 0; o < s; o++){
                if (frame->saved_registers[o] == frame->saved_registers[s])
                    return X86_FRAME_INVALID_FRAME;
            }
        }
        if (!function->block_count || !function->blocks)
            return X86_FRAME_INVALID_FRAME;
        const X86BasicBlock *entry = &function->blocks[0];
        size_t expected_prologue = frame->omit_frame_pointer ? frame->saved_count
            : 2 + frame->saved_count + (frame->local_size > 0 ? 1 : 0);
        if (entry->instruction_count < expected_prologue)
            return X86_FRAME_INVALID_FRAME;
        size_t prologue_base = frame->omit_frame_pointer ? 0 : 2;
        if (!frame->omit_frame_pointer){
            if (entry->instructions[0].op != X86_PUSH || !reg_operand_is(&entry->instructions[0], X86_RBP))
                return X86_FRAME_INVALID_FRAME;
            if (entry->instructions[1].op != X86_MOV || entry->instructions[1].operand_count != 2 ||
                entry->instructions[1].operands[0].reg != X86_RBP || entry->instructions[1].operands[1].reg != X86_RSP)
                return X86_FRAME_INVALID_FRAME;
        }
        for (size_t s = 0; s < frame->saved_count; s++){
            const X86Instruction *push = &entry->instructions[prologue_base + s];
            if (push->op != X86_PUSH || !reg_operand_is(push, frame->saved_registers[s]))
                return X86_FRAME_INVALID_FRAME;
        }
        if (!frame->omit_frame_pointer && frame->local_size > 0){
            const X86Instruction *sub = &entry->instructions[2 + frame->saved_count];
            if (sub->op != X86_SUB || sub->operand_count != 2 || sub->operands[0].reg != X86_RSP ||
                sub->operands[1].kind != X86_OPERAND_IMMEDIATE || sub->operands[1].immediate != frame->local_size)
                return X86_FRAME_INVALID_FRAME;
        }
        int has_ret = 0;
        for (size_t b = 0; b < function->block_count; b++){
            const X86BasicBlock *block = &function->blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                const X86Instruction *instruction = &block->instructions[i];
                if (instruction->op == X86_RET){
                    has_ret = 1;
                    size_t epilogue_count = frame->saved_count + (frame->omit_frame_pointer ? 0 : 1) + (frame->local_size > 0 ? 1 : 0);
                    if (i < epilogue_count)
                        return X86_FRAME_INVALID_FRAME;
                    size_t base = i - epilogue_count;
                    size_t cursor = base;
                    if (frame->local_size > 0){
                        const X86Instruction *add = &block->instructions[cursor++];
                        if (add->op != X86_ADD || add->operand_count != 2 || add->operands[0].reg != X86_RSP ||
                            add->operands[1].kind != X86_OPERAND_IMMEDIATE || add->operands[1].immediate != frame->local_size)
                            return X86_FRAME_INVALID_FRAME;
                    }
                    for (size_t s = frame->saved_count; s > 0; s--){
                        const X86Instruction *pop = &block->instructions[cursor++];
                        if (pop->op != X86_POP || !reg_operand_is(pop, frame->saved_registers[s - 1]))
                            return X86_FRAME_INVALID_FRAME;
                    }
                    if (!frame->omit_frame_pointer){
                        const X86Instruction *pop_rbp = &block->instructions[cursor++];
                        if (pop_rbp->op != X86_POP || !reg_operand_is(pop_rbp, X86_RBP))
                            return X86_FRAME_INVALID_FRAME;
                    }
                }
                for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
                    const X86Operand *operand = &instruction->operands[o];
                    if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind != X86_SLOT_NONE){
                        const X86StackSlot *slot = find_frame_slot(frame, operand->slot_kind, operand->slot_id);
                        if (!slot || operand->displacement != slot->offset || operand->base != X86_RBP)
                            return X86_FRAME_INVALID_FRAME;
                    }
                }
                for (size_t a = 0; a < instruction->argument_count; a++){
                    const X86Operand *operand = &instruction->arguments[a];
                    if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind != X86_SLOT_NONE){
                        const X86StackSlot *slot = find_frame_slot(frame, operand->slot_kind, operand->slot_id);
                        if (!slot || operand->displacement != slot->offset || operand->base != X86_RBP)
                            return X86_FRAME_INVALID_FRAME;
                    }
                }
            }
        }
        if (!has_ret)
            return X86_FRAME_INVALID_FRAME;
        for (size_t p = 0; p < function->parameter_count; p++){
            const X86Operand *operand = &function->parameters[p].location;
            if (operand->kind == X86_OPERAND_MEMORY && operand->slot_kind != X86_SLOT_NONE){
                const X86StackSlot *slot = find_frame_slot(frame, operand->slot_kind, operand->slot_id);
                if (!slot || operand->displacement != slot->offset)
                    return X86_FRAME_INVALID_FRAME;
            }
        }
    }
    return X86_FRAME_OK;
}
const char *x86_frame_status_string(X86FrameStatus status){
    switch (status){
    case X86_FRAME_OK: return "ok";
    case X86_FRAME_INVALID_MODULE: return "invalid module";
    case X86_FRAME_INVALID_MIR: return "invalid MIR";
    case X86_FRAME_INVALID_FRAME: return "invalid frame";
    case X86_FRAME_OVERFLOW: return "frame overflow";
    case X86_FRAME_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
