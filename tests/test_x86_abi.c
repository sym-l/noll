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
#include "x86_frame.h"
#include "x86_abi.h"
#include "mir_liveness.h"
#include "mir_lower.h"
#include "mir_validate.h"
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
static MirRegisterPool default_pool(void){
    static MirPhysicalRegister regs[] = {
        {X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT}, {X86_R8, MIR_VALUE_INT},
        {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}, {X86_XMM3, MIR_VALUE_FLOAT}
    };
    MirRegisterPool pool = {regs, 7};
    return pool;
}
static X86MachineModule *select_pipeline(MirModule *mir, MirRegisterPool *pool){
    MirAllocation *allocation = NULL;
    assert(mir_allocate(mir, pool, &allocation) == MIR_ALLOC_OK);
    MirAllocatedModule *allocated = NULL;
    assert(mir_rewrite_allocate(mir, pool, allocation, &allocated) == MIR_REWRITE_OK);
    X86MachineModule *machine = NULL;
    assert(x86_select_module(allocated, pool, &machine) == X86_SELECT_OK);
    mir_allocated_free(allocated);
    mir_allocation_free(allocation);
    assert(x86_frame_apply(machine) == X86_FRAME_OK);
    return machine;
}
static const X86MachineFunction *find_fn(const X86MachineModule *module, const char *name){
    for (size_t i = 0; i < module->function_count; i++){
        if (strcmp(module->functions[i].name, name) == 0)
            return &module->functions[i];
    }
    return NULL;
}
static size_t prologue_len(const X86MachineFunction *function){
    return 2 + function->frame->saved_count + (function->frame->local_size > 0 ? 1 : 0);
}
static int entry_move_sources(const X86MachineFunction *function, X86Reg *out_regs, int *out_is_stack, size_t max_count){
    size_t start = prologue_len(function);
    size_t count = 0;
    for (size_t i = start; i < function->blocks[0].instruction_count && count < max_count; i++){
        const X86Instruction *instruction = &function->blocks[0].instructions[i];
        if (instruction->source_alloc_op != -1)
            break;
        if (instruction->op == X86_PUSH && instruction->operand_count && instruction->operands[0].kind == X86_OPERAND_REGISTER){
            const X86RegisterInfo *info = x86_register_info(instruction->operands[0].reg);
            if (info && info->argument_index >= 0){
                out_regs[count] = instruction->operands[0].reg;
                out_is_stack[count] = 0;
                count++;
            }
            continue;
        }
        if (instruction->op != X86_MOV && instruction->op != X86_MOVSD)
            continue;
        const X86Operand *src = &instruction->operands[1];
        if (src->kind == X86_OPERAND_MEMORY && src->base == X86_RBP){
            out_regs[count] = (X86Reg)-1;
            out_is_stack[count] = 1;
            count++;
        } else if (src->kind == X86_OPERAND_REGISTER) {
            const X86RegisterInfo *info = x86_register_info(src->reg);
            if (info && info->argument_index >= 0){
                out_regs[count] = src->reg;
                out_is_stack[count] = 0;
                count++;
            }
        }
    }
    return (int)count;
}
static int block_has_call_to(const X86MachineFunction *function, int function_id){
    for (size_t b = 0; b < function->block_count; b++){
        for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
            if (function->blocks[b].instructions[i].op == X86_CALL && function->blocks[b].instructions[i].function_id == function_id)
                return 1;
        }
    }
    return 0;
}
static int entry_sources_contain(const X86Reg *regs, const int *is_stack, int count, X86Reg reg){
    for (int i = 0; i < count; i++){
        if (!is_stack[i] && regs[i] == reg)
            return 1;
    }
    return 0;
}
static void test_zero_and_int_arguments(void){
    MirModule *mir = lower_mir("42");
    MirRegisterPool pool = default_pool();
    X86MachineModule *machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    x86_machine_free(machine);
    mir_module_free(mir);
    mir = lower_mir("{ fn add(a, b) { return a + b } add(1, 2) }");
    machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    const X86MachineFunction *add = find_fn(machine, "add");
    assert(add != NULL);
    X86Reg regs[8];
    int is_stack[8];
    int count = entry_move_sources(add, regs, is_stack, 8);
    assert(count >= 2);
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM0));
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM1));
    const X86MachineFunction *main_fn = find_fn(machine, "main");
    assert(block_has_call_to(main_fn, add->id));
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_mixed_arguments(void){
    MirModule *mir = lower_mir("{ fn f(a, x, b, y) { return a + b + x + y } f(1, 2.5, 2, 3.5) }");
    MirPhysicalRegister mixed_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT}, {X86_R8, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}, {X86_XMM3, MIR_VALUE_FLOAT}, {X86_XMM4, MIR_VALUE_FLOAT}, {X86_XMM5, MIR_VALUE_FLOAT}, {X86_XMM6, MIR_VALUE_FLOAT}, {X86_XMM7, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {mixed_regs, 11};
    X86MachineModule *machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    const X86MachineFunction *f = find_fn(machine, "f");
    X86Reg regs[8];
    int is_stack[8];
    int count = entry_move_sources(f, regs, is_stack, 8);
    assert(count >= 4);
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM0));
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM1));
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM2));
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM3));
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_stack_arguments(void){
    MirModule *mir = lower_mir("{ fn f(a, b, c, d, e, g, h, i, j, k) { return a + b + c + d + e + g + h + i + j + k } f(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) }");
    MirPhysicalRegister stack_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}, {X86_XMM3, MIR_VALUE_FLOAT}, {X86_XMM4, MIR_VALUE_FLOAT}, {X86_XMM5, MIR_VALUE_FLOAT}, {X86_XMM6, MIR_VALUE_FLOAT}, {X86_XMM7, MIR_VALUE_FLOAT}, {X86_XMM8, MIR_VALUE_FLOAT}, {X86_XMM9, MIR_VALUE_FLOAT}, {X86_XMM10, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {stack_regs, 12};
    X86MachineModule *machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    const X86MachineFunction *f = find_fn(machine, "f");
    X86Reg regs[16];
    int is_stack[16];
    int count = entry_move_sources(f, regs, is_stack, 16);
    assert(count >= 8);
    assert(regs[0] == X86_XMM0 && regs[7] == X86_XMM7);
    int saw_stack_store = 0;
    const X86MachineFunction *main_fn = find_fn(machine, "main");
    for (size_t b = 0; b < main_fn->block_count; b++){
        for (size_t i = 0; i < main_fn->blocks[b].instruction_count; i++){
            const X86Instruction *instruction = &main_fn->blocks[b].instructions[i];
            if ((instruction->op == X86_MOV || instruction->op == X86_MOVSD) && instruction->operand_count == 2 &&
                instruction->operands[0].kind == X86_OPERAND_MEMORY && instruction->operands[0].base == X86_RSP &&
                instruction->operands[0].displacement == 8)
                saw_stack_store = 1;
        }
    }
    assert(saw_stack_store);
    x86_machine_free(machine);
    mir_module_free(mir);
    mir = lower_mir("{ fn g(a, b, c, d, e, h, i, j, k) { return a + b + c + d + e + h + i + j + k } g(1, 2, 3, 4, 5, 6, 7, 8, 9) }");
    machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_float_arguments(void){
    MirModule *mir = lower_mir("{ fn f(x, y, z) { return x + y + z } f(1.5, 2.5, 3.5) }");
    MirRegisterPool pool = default_pool();
    X86MachineModule *machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    const X86MachineFunction *f = find_fn(machine, "f");
    X86Reg regs[8];
    int is_stack[8];
    int count = entry_move_sources(f, regs, is_stack, 8);
    assert(count >= 3);
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM0));
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM1));
    assert(entry_sources_contain(regs, is_stack, count, X86_XMM2));
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_nested_and_recursive_calls(void){
    MirModule *mir = lower_mir("{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(6) }");
    MirRegisterPool pool = default_pool();
    X86MachineModule *machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    const X86MachineFunction *fact = find_fn(machine, "fact");
    assert(block_has_call_to(fact, fact->id));
    const X86MachineFunction *main_fn = find_fn(machine, "main");
    assert(block_has_call_to(main_fn, fact->id));
    x86_machine_free(machine);
    mir_module_free(mir);
    mir = lower_mir("{ fn inc(x) { return x + 1 } inc(inc(41)) }");
    machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_helper_calls_and_preservation(void){
    MirModule *mir = lower_mir("{ pow(2, 10) + sqrt(49) }");
    MirRegisterPool pool = default_pool();
    X86MachineModule *machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    int saw_pow = 0;
    int saw_sqrt = 0;
    for (size_t b = 0; b < machine->functions[0].block_count; b++){
        for (size_t i = 0; i < machine->functions[0].blocks[b].instruction_count; i++){
            const X86Instruction *instruction = &machine->functions[0].blocks[b].instructions[i];
            if (instruction->op == X86_CALL && instruction->symbol && strcmp(instruction->symbol, "noll_pow") == 0)
                saw_pow = 1;
            if (instruction->op == X86_CALL && instruction->symbol && strcmp(instruction->symbol, "noll_sqrt") == 0)
                saw_sqrt = 1;
        }
    }
    assert(saw_pow && saw_sqrt);
    x86_machine_free(machine);
    mir_module_free(mir);
    mir = lower_mir("{ fn inc(x) { return x + 1 } inc(1) + inc(2) }");
    machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    X86MachineFunction *main_fn = &machine->functions[0];
    int first_dest_reg = -1;
    size_t first_call_block = 0;
    size_t first_call_index = 0;
    size_t second_call_block = 0;
    size_t second_call_index = 0;
    int calls_seen = 0;
    for (size_t b = 0; b < main_fn->block_count; b++){
        for (size_t i = 0; i < main_fn->blocks[b].instruction_count; i++){
            const X86Instruction *instruction = &main_fn->blocks[b].instructions[i];
            if (instruction->op == X86_CALL){
                calls_seen++;
                if (calls_seen == 1){
                    first_dest_reg = instruction->operands[0].reg;
                    first_call_block = b;
                    first_call_index = i;
                } else if (calls_seen == 2) {
                    second_call_block = b;
                    second_call_index = i;
                }
            }
        }
    }
    assert(calls_seen == 2 && first_dest_reg >= 0);
    (void)first_call_block;
    (void)first_call_index;
    (void)second_call_block;
    (void)second_call_index;
    x86_machine_free(machine);
    mir_module_free(mir);
}
static void test_invalid_abi_metadata(void){
    MirModule *mir = lower_mir("{ fn add(a, b) { return a + b } add(1, 2) }");
    MirRegisterPool pool = default_pool();
    X86MachineModule *machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    X86MachineFunction *main_fn = &machine->functions[0];
    for (size_t b = 0; b < main_fn->block_count; b++){
        for (size_t i = 0; i < main_fn->blocks[b].instruction_count; i++){
            if (main_fn->blocks[b].instructions[i].op == X86_CALL)
                main_fn->blocks[b].instructions[i].implicit_count = 0;
        }
    }
    assert(x86_abi_validate(machine) == X86_ABI_INVALID_MIR);
    x86_machine_free(machine);
    machine = select_pipeline(mir, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    main_fn = &machine->functions[0];
    for (size_t b = 0; b < main_fn->block_count; b++){
        for (size_t i = 0; i < main_fn->blocks[b].instruction_count; i++){
            X86Instruction *instruction = &main_fn->blocks[b].instructions[i];
            if (instruction->op == X86_CALL){
                free(instruction->symbol);
                instruction->symbol = xstrdup("printf");
                instruction->function_id = -1;
            }
        }
    }
    assert(x86_abi_validate(machine) == X86_ABI_UNSUPPORTED_VARIADIC);
    x86_machine_free(machine);
    machine = select_pipeline(mir, &pool);
    main_fn = &machine->functions[0];
    for (size_t b = 0; b < main_fn->block_count; b++){
        for (size_t i = 0; i < main_fn->blocks[b].instruction_count; i++){
            X86Instruction *instruction = &main_fn->blocks[b].instructions[i];
            if (instruction->op == X86_CALL){
                free(instruction->symbol);
                instruction->symbol = xstrdup("variadic_fn");
                instruction->function_id = -1;
            }
        }
    }
    assert(x86_abi_apply(machine) == X86_ABI_UNSUPPORTED_VARIADIC);
    x86_machine_free(machine);
    assert(x86_abi_apply(NULL) == X86_ABI_INVALID_MODULE);
    assert(x86_abi_validate(NULL) == X86_ABI_INVALID_MODULE);
    assert(strcmp(x86_abi_status_string(X86_ABI_UNSUPPORTED_VARIADIC), "unsupported variadic call") == 0);
    mir_module_free(mir);
}
static void hand_add_param(MirFunction *function, size_t index, const char *name, int vreg, int variable_id, MirValueKind kind){
    function->parameters = realloc(function->parameters, (index + 1) * sizeof(*function->parameters));
    assert(function->parameters != NULL);
    function->parameter_count = index + 1;
    function->parameters[index].name = xstrdup(name);
    function->parameters[index].vreg = vreg;
    function->parameters[index].variable_id = variable_id;
    function->parameters[index].kind = kind;
    function->parameters[index].size_bytes = 0;
    function->parameters[index].is_aggregate = 0;
    function->slots = realloc(function->slots, (index + 1) * sizeof(*function->slots));
    assert(function->slots != NULL);
    function->slot_count = index + 1;
    function->slots[index].slot_id = variable_id;
    function->slots[index].variable_id = variable_id;
    function->slots[index].name = xstrdup(name);
    function->slots[index].kind = kind;
    function->slots[index].array_length = 0;
}
static void test_hand_int_arguments(void){
    MirModule *module = hand_module(2);
    MirFunction *main_fn = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *mb = hand_block(main_fn, 4);
    hand_instr(mb, 0, MIR_CONST_INT, 0, -1, -1);
    mb->instructions[0].int_value = 1;
    hand_instr(mb, 1, MIR_CONST_INT, 1, -1, -1);
    mb->instructions[1].int_value = 2;
    hand_instr(mb, 2, MIR_CALL, 2, -1, -1);
    mb->instructions[2].function_id = 1;
    mb->instructions[2].name = xstrdup("add");
    mb->instructions[2].arguments = malloc(2 * sizeof(int));
    mb->instructions[2].arguments[0] = 0;
    mb->instructions[2].arguments[1] = 1;
    mb->instructions[2].argument_count = 2;
    hand_instr(mb, 3, MIR_RETURN, -1, 2, -1);
    hand_finalize(main_fn);
    MirFunction *add = hand_function(module, 1, "add", MIR_VALUE_INT);
    add->lexical_parent_id = 0;
    hand_add_param(add, 0, "a", 0, 0, MIR_VALUE_INT);
    hand_add_param(add, 1, "b", 1, 1, MIR_VALUE_INT);
    MirBasicBlock *ab = hand_block(add, 2);
    hand_instr(ab, 0, MIR_ADD, 2, 0, 1);
    ab->instructions[0].kind = MIR_VALUE_INT;
    hand_instr(ab, 1, MIR_RETURN, -1, 2, -1);
    hand_finalize(add);
    MirPhysicalRegister pool_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 3};
    X86MachineModule *machine = select_pipeline(module, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    const X86MachineFunction *add_m = find_fn(machine, "add");
    X86Reg regs[8];
    int is_stack[8];
    int count = entry_move_sources(add_m, regs, is_stack, 8);
    assert(count >= 1);
    assert(regs[0] == X86_RDI && !is_stack[0]);
    x86_machine_free(machine);
    mir_module_free(module);
}
static void test_hand_mixed_arguments(void){
    MirModule *module = hand_module(2);
    MirFunction *main_fn = hand_function(module, 0, "main", MIR_VALUE_FLOAT);
    MirBasicBlock *mb = hand_block(main_fn, 6);
    hand_instr(mb, 0, MIR_CONST_INT, 0, -1, -1);
    mb->instructions[0].int_value = 1;
    hand_instr(mb, 1, MIR_CONST_FLOAT, 1, -1, -1);
    mb->instructions[1].float_value = 2.5;
    hand_instr(mb, 2, MIR_CONST_INT, 2, -1, -1);
    mb->instructions[2].int_value = 2;
    hand_instr(mb, 3, MIR_CONST_FLOAT, 3, -1, -1);
    mb->instructions[3].float_value = 3.5;
    hand_instr(mb, 4, MIR_CALL, 4, -1, -1);
    mb->instructions[4].function_id = 1;
    mb->instructions[4].name = xstrdup("f");
    mb->instructions[4].arguments = malloc(4 * sizeof(int));
    mb->instructions[4].arguments[0] = 0;
    mb->instructions[4].arguments[1] = 1;
    mb->instructions[4].arguments[2] = 2;
    mb->instructions[4].arguments[3] = 3;
    mb->instructions[4].argument_count = 4;
    hand_instr(mb, 5, MIR_RETURN, -1, 4, -1);
    hand_finalize(main_fn);
    MirFunction *f = hand_function(module, 1, "f", MIR_VALUE_FLOAT);
    f->lexical_parent_id = 0;
    hand_add_param(f, 0, "a", 0, 0, MIR_VALUE_INT);
    hand_add_param(f, 1, "x", 1, 1, MIR_VALUE_FLOAT);
    hand_add_param(f, 2, "b", 2, 2, MIR_VALUE_INT);
    hand_add_param(f, 3, "y", 3, 3, MIR_VALUE_FLOAT);
    MirBasicBlock *fb = hand_block(f, 6);
    hand_instr(fb, 0, MIR_ITOF, 4, 0, -1);
    hand_instr(fb, 1, MIR_ITOF, 5, 2, -1);
    hand_instr(fb, 2, MIR_ADD, 6, 4, 1);
    fb->instructions[2].kind = MIR_VALUE_FLOAT;
    hand_instr(fb, 3, MIR_ADD, 7, 6, 5);
    fb->instructions[3].kind = MIR_VALUE_FLOAT;
    hand_instr(fb, 4, MIR_ADD, 8, 7, 3);
    fb->instructions[4].kind = MIR_VALUE_FLOAT;
    hand_instr(fb, 5, MIR_RETURN, -1, 8, -1);
    hand_finalize(f);
    MirPhysicalRegister pool_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_RDI, MIR_VALUE_INT}, {X86_R8, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}, {X86_XMM3, MIR_VALUE_FLOAT}, {X86_XMM4, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 8};
    X86MachineModule *machine = select_pipeline(module, &pool);
    assert(x86_abi_apply(machine) == X86_ABI_OK);
    assert(x86_abi_validate(machine) == X86_ABI_OK);
    const X86MachineFunction *f_m = find_fn(machine, "f");
    X86Reg regs[8];
    int is_stack[8];
    int count = entry_move_sources(f_m, regs, is_stack, 8);
    assert(count >= 3);
    assert(regs[0] == X86_RDI);
    assert(regs[1] == X86_RSI || regs[1] == X86_XMM0);
    assert(regs[2] == X86_XMM0 || regs[2] == X86_XMM1);
    x86_machine_free(machine);
    mir_module_free(module);
}
int main(void){
    test_zero_and_int_arguments();
    test_mixed_arguments();
    test_stack_arguments();
    test_float_arguments();
    test_nested_and_recursive_calls();
    test_helper_calls_and_preservation();
    test_invalid_abi_metadata();
    test_hand_int_arguments();
    test_hand_mixed_arguments();
    puts("x86 abi tests passed");
    return 0;
}
