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
#include "mir_alloc.h"
#include "mir_interpreter.h"
#include "mir_lower.h"
#include "mir_rewrite.h"
#include "x86_target.h"
#include "x86_mir.h"
#include "x86_select.h"
#include "x86_frame.h"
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
static X86MachineModule *select_from_mir(MirModule *mir, MirRegisterPool *pool){
    MirAllocation *allocation = NULL;
    assert(mir_allocate(mir, pool, &allocation) == MIR_ALLOC_OK);
    MirAllocatedModule *allocated = NULL;
    assert(mir_rewrite_allocate(mir, pool, allocation, &allocated) == MIR_REWRITE_OK);
    X86MachineModule *machine = NULL;
    assert(x86_select_module(allocated, pool, &machine) == X86_SELECT_OK);
    mir_allocated_free(allocated);
    mir_allocation_free(allocation);
    return machine;
}
static void test_layout_core(void){
    X86StackFrame *frame = NULL;
    assert(x86_frame_layout(0, NULL, 0, NULL, 0, 16, &frame) == X86_FRAME_OK);
    assert(frame->slot_count == 0 && frame->saved_count == 0);
    assert(frame->total_size % 16 == 8);
    assert(frame->total_size == 24);
    x86_frame_free(frame);
    X86FrameSlotInput one[] = {{X86_SLOT_LOCAL, 5, 8, 8, MIR_VALUE_FLOAT}};
    assert(x86_frame_layout(0, one, 1, NULL, 0, 16, &frame) == X86_FRAME_OK);
    assert(frame->slots[0].offset == -16);
    assert(frame->local_size == 16 && frame->total_size == 24);
    x86_frame_free(frame);
    X86FrameSlotInput mixed[] = {
        {X86_SLOT_LOCAL, 0, 4, 4, MIR_VALUE_INT},
        {X86_SLOT_SPILL, 0, 8, 8, MIR_VALUE_FLOAT},
        {X86_SLOT_LOCAL, 1, 8, 8, MIR_VALUE_FLOAT}
    };
    assert(x86_frame_layout(3, mixed, 3, NULL, 0, 16, &frame) == X86_FRAME_OK);
    assert(frame->function_id == 3);
    assert(frame->slots[0].offset == -12);
    assert(frame->slots[1].offset == -24);
    assert(frame->slots[2].offset == -32);
    assert(frame->total_size % 16 == 8);
    x86_frame_free(frame);
    X86Reg saved[] = {X86_RBX, X86_R12};
    assert(x86_frame_layout(0, one, 1, saved, 2, 16, &frame) == X86_FRAME_OK);
    assert(frame->saved_count == 2);
    assert(frame->slots[0].offset == -32);
    assert(frame->local_size == 16 && frame->total_size == 40);
    x86_frame_free(frame);
}
static void test_layout_rejections(void){
    X86StackFrame *frame = (X86StackFrame *)1;
    /* Large widths are accounted in int64 and exceed the imm32 range
     * the prologue SUB can encode; layout itself succeeds. */
    X86FrameSlotInput overflow_slots[] = {
        {X86_SLOT_LOCAL, 0, 8, 8, MIR_VALUE_INT},
        {X86_SLOT_LOCAL, 1, 0x7fffffff, 8, MIR_VALUE_INT},
        {X86_SLOT_LOCAL, 2, 0x7fffffff, 8, MIR_VALUE_INT},
        {X86_SLOT_LOCAL, 3, 0x7fffffff, 8, MIR_VALUE_INT}
    };
    assert(x86_frame_layout(0, overflow_slots, 4, NULL, 0, 16, &frame) == X86_FRAME_OK);
    assert(frame != NULL && frame->local_size > 2147483647LL);
    x86_frame_free(frame);
    frame = (X86StackFrame *)1;
    X86FrameSlotInput bad_align[] = {{X86_SLOT_LOCAL, 0, 8, 3, MIR_VALUE_INT}};
    assert(x86_frame_layout(0, bad_align, 1, NULL, 0, 16, &frame) == X86_FRAME_INVALID_FRAME);
    assert(frame == NULL);
    X86FrameSlotInput dup[] = {
        {X86_SLOT_LOCAL, 0, 8, 8, MIR_VALUE_INT},
        {X86_SLOT_LOCAL, 0, 8, 8, MIR_VALUE_FLOAT}
    };
    frame = (X86StackFrame *)1;
    assert(x86_frame_layout(0, dup, 2, NULL, 0, 16, &frame) == X86_FRAME_INVALID_FRAME);
    assert(frame == NULL);
    X86Reg bad_saved[] = {X86_RBP};
    frame = (X86StackFrame *)1;
    assert(x86_frame_layout(0, NULL, 0, bad_saved, 1, 16, &frame) == X86_FRAME_INVALID_FRAME);
    assert(frame == NULL);
    X86Reg caller_saved[] = {X86_RCX};
    frame = (X86StackFrame *)1;
    assert(x86_frame_layout(0, NULL, 0, caller_saved, 1, 16, &frame) == X86_FRAME_INVALID_FRAME);
    assert(frame == NULL);
    frame = (X86StackFrame *)1;
    assert(x86_frame_layout(0, NULL, 0, NULL, 0, 8, &frame) == X86_FRAME_INVALID_FRAME);
    assert(frame == NULL);
    assert(strcmp(x86_frame_status_string(X86_FRAME_OVERFLOW), "frame overflow") == 0);
    assert(x86_frame_status_string((X86FrameStatus)999) != NULL);
}
static void test_apply_locals_and_spills(void){
    MirModule *mir = lower_mir("{ let x = 10; let y = 20; let z = x + y * 2; z }");
    MirPhysicalRegister pool_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 4};
    X86MachineModule *machine = select_from_mir(mir, &pool);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    assert(x86_frame_validate(machine) == X86_FRAME_OK);
    const X86StackFrame *frame = machine->functions[0].frame;
    assert(frame != NULL && frame->total_size % 16 == 8);
    int local_slots = 0;
    int spill_slots = 0;
    for (size_t i = 0; i < frame->slot_count; i++){
        assert(frame->slots[i].offset < 0);
        assert(frame->slots[i].offset % frame->slots[i].alignment == 0);
        if (frame->slots[i].slot_kind == X86_SLOT_LOCAL)
            local_slots++;
        if (frame->slots[i].slot_kind == X86_SLOT_SPILL)
            spill_slots++;
    }
    assert(local_slots == 3);
    assert(spill_slots >= 1);
    const X86BasicBlock *entry = &machine->functions[0].blocks[0];
    assert(entry->instructions[0].op == X86_PUSH);
    assert(entry->instructions[0].operands[0].reg == X86_RBP);
    assert(entry->instructions[1].op == X86_MOV);
    assert(entry->instructions[1].operands[0].reg == X86_RBP);
    assert(entry->instructions[1].operands[1].reg == X86_RSP);
    size_t mem_checked = 0;
    for (size_t b = 0; b < machine->functions[0].block_count; b++){
        for (size_t i = 0; i < machine->functions[0].blocks[b].instruction_count; i++){
            const X86Instruction *instruction = &machine->functions[0].blocks[b].instructions[i];
            for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
                if (instruction->operands[o].kind == X86_OPERAND_MEMORY && instruction->operands[o].slot_kind != X86_SLOT_NONE){
                    assert(instruction->operands[o].displacement < 0);
                    mem_checked++;
                }
            }
        }
    }
    assert(mem_checked > 0);
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_callee_saved_preservation(void){
    MirModule *mir = lower_mir("{ let c = (1 < 2) + 5; c }");
    MirPhysicalRegister pool_regs[] = {{X86_RBX, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 3};
    X86MachineModule *machine = select_from_mir(mir, &pool);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    assert(x86_frame_validate(machine) == X86_FRAME_OK);
    const X86StackFrame *frame = machine->functions[0].frame;
    int has_rbx = 0;
    for (size_t i = 0; i < frame->saved_count; i++){
        if (frame->saved_registers[i] == X86_RBX)
            has_rbx++;
    }
    assert(has_rbx == 1);
    int saw_push_rbx = 0;
    int saw_pop_rbx = 0;
    for (size_t b = 0; b < machine->functions[0].block_count; b++){
        for (size_t i = 0; i < machine->functions[0].blocks[b].instruction_count; i++){
            const X86Instruction *instruction = &machine->functions[0].blocks[b].instructions[i];
            if (instruction->op == X86_PUSH && instruction->operand_count && instruction->operands[0].reg == X86_RBX)
                saw_push_rbx = 1;
            if (instruction->op == X86_POP && instruction->operand_count && instruction->operands[0].reg == X86_RBX)
                saw_pop_rbx = 1;
        }
    }
    assert(saw_push_rbx && saw_pop_rbx);
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_multiple_returns_and_nested_calls(void){
    MirModule *mir = lower_mir("{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(6) }");
    MirPhysicalRegister pool_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 4};
    X86MachineModule *machine = select_from_mir(mir, &pool);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    assert(x86_frame_validate(machine) == X86_FRAME_OK);
    size_t ret_count = 0;
    size_t pop_rbp_before_ret = 0;
    for (size_t f = 0; f < machine->function_count; f++){
        assert(machine->functions[f].frame != NULL);
        assert(machine->functions[f].frame->total_size % 16 == 8);
        for (size_t b = 0; b < machine->functions[f].block_count; b++){
            const X86BasicBlock *block = &machine->functions[f].blocks[b];
            for (size_t i = 0; i < block->instruction_count; i++){
                if (block->instructions[i].op == X86_RET){
                    ret_count++;
                    assert(i > 0);
                    assert(block->instructions[i - 1].op == X86_POP);
                    assert(block->instructions[i - 1].operands[0].reg == X86_RBP);
                    pop_rbp_before_ret++;
                }
            }
        }
    }
    assert(ret_count >= 2);
    assert(pop_rbp_before_ret == ret_count);
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_empty_and_large_frames(void){
    MirModule *mir = lower_mir("42");
    MirPhysicalRegister pool_regs[] = {{X86_XMM1, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 1};
    X86MachineModule *machine = select_from_mir(mir, &pool);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    assert(x86_frame_validate(machine) == X86_FRAME_OK);
    assert(machine->functions[0].frame->omit_frame_pointer == 1);
    assert(machine->functions[0].frame->total_size == 0);
    x86_machine_free(machine);
    mir_module_free(mir);
    char source[65536];
    strcpy(source, "{ let x0 = 0; ");
    for (int i = 1; i < 100; i++){
        char part[64];
        snprintf(part, sizeof(part), "let x%d = x%d + 1; ", i, i - 1);
        strcat(source, part);
    }
    strcat(source, "x99 }");
    mir = lower_mir(source);
    MirPhysicalRegister float_regs[] = {{X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool float_pool = {float_regs, 2};
    machine = select_from_mir(mir, &float_pool);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    assert(x86_frame_validate(machine) == X86_FRAME_OK);
    const X86StackFrame *frame = machine->functions[0].frame;
    assert(frame->slot_count >= 100);
    assert(frame->local_size >= 800);
    for (size_t i = 1; i < frame->slot_count; i++)
        assert(frame->slots[i].offset < frame->slots[i - 1].offset);
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_frame_validator_rejects(void){
    MirModule *mir = lower_mir("{ let x = 10; let y = 20; x + y }");
    MirPhysicalRegister pool_regs[] = {{X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 2};
    X86MachineModule *machine = select_from_mir(mir, &pool);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    assert(x86_frame_validate(machine) == X86_FRAME_OK);
    machine->functions[0].frame->slots[0].offset += 4;
    assert(x86_frame_validate(machine) == X86_FRAME_INVALID_FRAME);
    x86_machine_free(machine);
    machine = select_from_mir(mir, &pool);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    machine->functions[0].blocks[0].instructions[0].op = X86_NOP;
    assert(x86_frame_validate(machine) == X86_FRAME_INVALID_FRAME);
    x86_machine_free(machine);
    machine = select_from_mir(mir, &pool);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    assert(x86_frame_apply(machine) == X86_FRAME_INVALID_FRAME);
    x86_machine_free(machine);
    assert(x86_frame_apply(NULL) == X86_FRAME_INVALID_MODULE);
    assert(x86_frame_validate(NULL) == X86_FRAME_INVALID_MODULE);
    mir_module_free(mir);
}
static void test_frame_determinism(void){
    MirModule *mir = lower_mir("{ let x = 10; let y = 20; x + y * 2 }");
    MirPhysicalRegister pool_regs[] = {{X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 2};
    X86MachineModule *first = select_from_mir(mir, &pool);
    X86MachineModule *second = select_from_mir(mir, &pool);
    assert(x86_frame_apply(first) == X86_FRAME_OK);
    assert(x86_frame_apply(second) == X86_FRAME_OK);
    const X86StackFrame *fa = first->functions[0].frame;
    const X86StackFrame *fb = second->functions[0].frame;
    assert(fa->slot_count == fb->slot_count);
    assert(fa->local_size == fb->local_size && fa->total_size == fb->total_size);
    assert(fa->saved_count == fb->saved_count);
    for (size_t i = 0; i < fa->slot_count; i++){
        assert(fa->slots[i].slot_kind == fb->slots[i].slot_kind);
        assert(fa->slots[i].slot_id == fb->slots[i].slot_id);
        assert(fa->slots[i].offset == fb->slots[i].offset);
    }
    x86_machine_free(first);
    x86_machine_free(second);
    mir_module_free(mir);
}
int main(void){
    test_layout_core();
    test_layout_rejections();
    test_apply_locals_and_spills();
    test_callee_saved_preservation();
    test_multiple_returns_and_nested_calls();
    test_empty_and_large_frames();
    test_frame_validator_rejects();
    test_frame_determinism();
    puts("x86 frame tests passed");
    return 0;
}
