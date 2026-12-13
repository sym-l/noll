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
static MirAllocation *allocate_ok(const MirModule *module, const MirRegisterPool *pool){
    MirAllocation *allocation = NULL;
    assert(mir_allocate(module, pool, &allocation) == MIR_ALLOC_OK);
    assert(allocation != NULL);
    assert(mir_allocation_validate(module, pool, allocation) == MIR_ALLOC_OK);
    return allocation;
}
static const MirVRegAssignment *assignment_of(const MirFunctionAllocation *function, int vreg){
    for (size_t i = 0; i < function->assignment_count; i++){
        if (function->assignments[i].vreg == vreg)
            return &function->assignments[i];
    }
    return NULL;
}
static void assert_register(const MirVRegAssignment *assignment, int physical){
    assert(assignment != NULL);
    assert(assignment->location == MIR_LOCATION_REGISTER);
    assert(assignment->physical_register == physical);
    assert(assignment->spill_slot == -1);
}
static void assert_spill(const MirVRegAssignment *assignment, int slot){
    assert(assignment != NULL);
    assert(assignment->location == MIR_LOCATION_SPILL);
    assert(assignment->physical_register == -1);
    assert(assignment->spill_slot == slot);
}
static MirModule *make_straightline(void){
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *block = hand_block(function, 6);
    hand_instr(block, 0, MIR_CONST_INT, 0, -1, -1);
    block->instructions[0].int_value = 10;
    hand_instr(block, 1, MIR_CONST_INT, 1, -1, -1);
    block->instructions[1].int_value = 20;
    hand_instr(block, 2, MIR_ADD, 2, 0, 1);
    block->instructions[2].kind = MIR_VALUE_INT;
    hand_instr(block, 3, MIR_MUL, 3, 2, 0);
    block->instructions[3].kind = MIR_VALUE_INT;
    hand_instr(block, 4, MIR_CONST_INT, 4, -1, -1);
    block->instructions[4].int_value = 99;
    hand_instr(block, 5, MIR_RETURN, -1, 3, -1);
    hand_finalize(function);
    return module;
}
static void test_straightline_spill_choice(void){
    MirModule *module = make_straightline();
    MirPhysicalRegister pool_regs[] = {{5, MIR_VALUE_INT}, {6, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 2};
    MirAllocation *allocation = allocate_ok(module, &pool);
    assert(allocation->function_count == 1);
    const MirFunctionAllocation *function = &allocation->functions[0];
    assert(function->assignment_count == 5);
    assert_register(assignment_of(function, 0), 5);
    assert_register(assignment_of(function, 1), 6);
    assert_spill(assignment_of(function, 2), 0);
    assert_register(assignment_of(function, 3), 6);
    assert_register(assignment_of(function, 4), 5);
    assert(function->spilled_register_count == 1);
    assert(function->spill_slot_count == 1);
    assert(assignment_of(function, 0)->kind == MIR_VALUE_INT);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_nonoverlapping_share(void){
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *block = hand_block(function, 4);
    hand_instr(block, 0, MIR_CONST_INT, 0, -1, -1);
    hand_instr(block, 1, MIR_ADD, 1, 0, 0);
    block->instructions[1].kind = MIR_VALUE_INT;
    hand_instr(block, 2, MIR_ADD, 2, 1, 1);
    block->instructions[2].kind = MIR_VALUE_INT;
    hand_instr(block, 3, MIR_RETURN, -1, 2, -1);
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{7, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 1};
    MirAllocation *allocation = allocate_ok(module, &pool);
    const MirFunctionAllocation *fn = &allocation->functions[0];
    assert_register(assignment_of(fn, 0), 7);
    assert_spill(assignment_of(fn, 1), 0);
    assert_register(assignment_of(fn, 2), 7);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_empty_pool_spills_and_reuse(void){
    MirModule *module = make_straightline();
    MirRegisterPool pool = {NULL, 0};
    MirAllocation *allocation = allocate_ok(module, &pool);
    const MirFunctionAllocation *function = &allocation->functions[0];
    assert(function->assignment_count == 5);
    assert_spill(assignment_of(function, 0), 0);
    assert_spill(assignment_of(function, 1), 1);
    assert_spill(assignment_of(function, 2), 2);
    assert_spill(assignment_of(function, 3), 1);
    assert_spill(assignment_of(function, 4), 0);
    assert(function->spilled_register_count == 5);
    assert(function->spill_slot_count == 3);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_register_classes(void){
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_FLOAT);
    MirBasicBlock *block = hand_block(function, 6);
    hand_instr(block, 0, MIR_CONST_FLOAT, 0, -1, -1);
    block->instructions[0].float_value = 1.5;
    hand_instr(block, 1, MIR_CONST_FLOAT, 1, -1, -1);
    block->instructions[1].float_value = 2.5;
    hand_instr(block, 2, MIR_CMP, 2, 0, 1);
    block->instructions[2].binary_op = BINARY_EQ;
    block->instructions[2].kind = MIR_VALUE_INT;
    hand_instr(block, 3, MIR_ITOF, 3, 2, -1);
    hand_instr(block, 4, MIR_ADD, 4, 0, 3);
    block->instructions[4].kind = MIR_VALUE_FLOAT;
    hand_instr(block, 5, MIR_RETURN, -1, 4, -1);
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{100, MIR_VALUE_FLOAT}, {200, MIR_VALUE_INT}, {101, MIR_VALUE_FLOAT}, {102, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 4};
    MirAllocation *allocation = allocate_ok(module, &pool);
    const MirFunctionAllocation *fn = &allocation->functions[0];
    assert(assignment_of(fn, 2)->kind == MIR_VALUE_INT);
    assert_register(assignment_of(fn, 2), 200);
    assert(assignment_of(fn, 0)->kind == MIR_VALUE_FLOAT);
    assert_register(assignment_of(fn, 0), 100);
    assert_register(assignment_of(fn, 1), 101);
    assert_register(assignment_of(fn, 3), 101);
    assert_register(assignment_of(fn, 4), 102);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_branch_hull_conservative(void){
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *b0 = hand_block(function, 3);
    hand_instr(b0, 0, MIR_CONST_INT, 0, -1, -1);
    b0->instructions[0].int_value = 1;
    hand_instr(b0, 1, MIR_CONST_INT, 1, -1, -1);
    b0->instructions[1].int_value = 9;
    hand_instr(b0, 2, MIR_BRANCH, -1, 0, -1);
    b0->instructions[2].label_id = 2;
    MirBasicBlock *b1 = hand_block(function, 2);
    hand_instr(b1, 0, MIR_ADD, 1, 1, 0);
    b1->instructions[0].kind = MIR_VALUE_INT;
    hand_instr(b1, 1, MIR_JUMP, -1, -1, -1);
    b1->instructions[1].label_id = 3;
    MirBasicBlock *b2 = hand_block(function, 2);
    hand_instr(b2, 0, MIR_MUL, 1, 1, 0);
    b2->instructions[0].kind = MIR_VALUE_INT;
    hand_instr(b2, 1, MIR_JUMP, -1, -1, -1);
    b2->instructions[1].label_id = 3;
    MirBasicBlock *b3 = hand_block(function, 1);
    hand_instr(b3, 0, MIR_RETURN, -1, 1, -1);
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{10, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 1};
    MirAllocation *allocation = allocate_ok(module, &pool);
    const MirFunctionAllocation *fn = &allocation->functions[0];
    assert_register(assignment_of(fn, 0), 10);
    assert_spill(assignment_of(fn, 1), 0);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_loop_spill_victim(void){
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *b0 = hand_block(function, 3);
    hand_instr(b0, 0, MIR_CONST_INT, 0, -1, -1);
    hand_instr(b0, 1, MIR_CONST_INT, 1, -1, -1);
    b0->instructions[1].int_value = 3;
    hand_instr(b0, 2, MIR_JUMP, -1, -1, -1);
    b0->instructions[2].label_id = 1;
    MirBasicBlock *b1 = hand_block(function, 2);
    hand_instr(b1, 0, MIR_CMP, 2, 0, 1);
    b1->instructions[0].binary_op = BINARY_LT;
    b1->instructions[0].kind = MIR_VALUE_INT;
    hand_instr(b1, 1, MIR_BRANCH, -1, 2, -1);
    b1->instructions[1].label_id = 3;
    MirBasicBlock *b2 = hand_block(function, 1);
    hand_instr(b2, 0, MIR_RETURN, -1, 0, -1);
    MirBasicBlock *b3 = hand_block(function, 3);
    hand_instr(b3, 0, MIR_CONST_INT, 3, -1, -1);
    b3->instructions[0].int_value = 1;
    hand_instr(b3, 1, MIR_ADD, 0, 0, 3);
    b3->instructions[1].kind = MIR_VALUE_INT;
    hand_instr(b3, 2, MIR_JUMP, -1, -1, -1);
    b3->instructions[2].label_id = 1;
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{10, MIR_VALUE_INT}, {11, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 2};
    MirAllocation *allocation = allocate_ok(module, &pool);
    const MirFunctionAllocation *fn = &allocation->functions[0];
    assert_register(assignment_of(fn, 0), 10);
    assert_spill(assignment_of(fn, 1), 0);
    assert_register(assignment_of(fn, 2), 11);
    assert_register(assignment_of(fn, 3), 11);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_unreachable_shares_after_expiry(void){
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *b0 = hand_block(function, 2);
    hand_instr(b0, 0, MIR_CONST_INT, 0, -1, -1);
    b0->instructions[0].int_value = 1;
    hand_instr(b0, 1, MIR_RETURN, -1, 0, -1);
    MirBasicBlock *b1 = hand_block(function, 2);
    hand_instr(b1, 0, MIR_CONST_INT, 1, -1, -1);
    b1->instructions[0].int_value = 2;
    hand_instr(b1, 1, MIR_JUMP, -1, -1, -1);
    b1->instructions[1].label_id = 0;
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{10, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 1};
    MirAllocation *allocation = allocate_ok(module, &pool);
    const MirFunctionAllocation *fn = &allocation->functions[0];
    assert_register(assignment_of(fn, 0), 10);
    assert_register(assignment_of(fn, 1), 10);
    mir_allocation_free(allocation);
    mir_module_free(module);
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
static size_t mir_function_index(const MirModule *module, const char *name){
    for (size_t i = 0; i < module->function_count; i++){
        if (strcmp(module->functions[i].name, name) == 0)
            return i;
    }
    assert(0);
    return 0;
}
static void test_lowered_parameters_calls_captures(void){
    MirModule *mir = lower_mir("{ fn add(a, b) { return a + b } add(1, 2) }");
    size_t add_index = mir_function_index(mir, "add");
    MirPhysicalRegister pool_regs[] = {{20, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 1};
    MirAllocation *allocation = allocate_ok(mir, &pool);
    const MirFunctionAllocation *add = &allocation->functions[add_index];
    int pa = mir->functions[add_index].parameters[0].vreg;
    int pb = mir->functions[add_index].parameters[1].vreg;
    assert_register(assignment_of(add, pa), 20);
    assert_spill(assignment_of(add, pb), 0);
    mir_allocation_free(allocation);
    mir_module_free(mir);
    mir = lower_mir("{ let c = 0; fn inc(x) { c = c + x; return c } inc(41) }");
    MirPhysicalRegister float_regs[] = {{30, MIR_VALUE_FLOAT}, {31, MIR_VALUE_FLOAT}};
    MirRegisterPool float_pool = {float_regs, 2};
    allocation = allocate_ok(mir, &float_pool);
    assert(allocation->function_count == mir->function_count);
    MirLiveness *live = NULL;
    assert(mir_liveness_analyze(mir, &live) == MIR_LIVENESS_OK);
    for (size_t i = 0; i < mir->function_count; i++)
        assert(allocation->functions[i].assignment_count == live->functions[i].register_count);
    mir_liveness_free(live);
    mir_allocation_free(allocation);
    mir_module_free(mir);
}
static void test_large_and_deterministic(void){
    char source[65536];
    strcpy(source, "{ let x0 = 0; ");
    for (int i = 1; i < 400; i++){
        char part[64];
        snprintf(part, sizeof(part), "let x%d = x%d + 1; ", i, i - 1);
        strcat(source, part);
    }
    strcat(source, "x399 }");
    MirModule *mir = lower_mir(source);
    MirPhysicalRegister pool_regs[] = {{1, MIR_VALUE_FLOAT}, {2, MIR_VALUE_FLOAT}, {3, MIR_VALUE_FLOAT}, {4, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 4};
    MirAllocation *first = allocate_ok(mir, &pool);
    MirAllocation *second = allocate_ok(mir, &pool);
    assert(first->functions[0].assignment_count == second->functions[0].assignment_count);
    for (size_t i = 0; i < first->functions[0].assignment_count; i++){
        const MirVRegAssignment *a = &first->functions[0].assignments[i];
        const MirVRegAssignment *b = &second->functions[0].assignments[i];
        assert(a->vreg == b->vreg && a->kind == b->kind && a->location == b->location);
        assert(a->physical_register == b->physical_register && a->spill_slot == b->spill_slot);
    }
    mir_allocation_free(first);
    mir_allocation_free(second);
    mir_module_free(mir);
}
static MirVRegAssignment *mutable_assignment(MirFunctionAllocation *function, int vreg){
    for (size_t i = 0; i < function->assignment_count; i++){
        if (function->assignments[i].vreg == vreg)
            return &function->assignments[i];
    }
    return NULL;
}
static void test_allocation_validator_rejects(void){
    MirModule *module = make_straightline();
    MirPhysicalRegister pool_regs[] = {{5, MIR_VALUE_INT}, {6, MIR_VALUE_INT}, {9, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 3};
    MirAllocation *allocation = allocate_ok(module, &pool);
    MirFunctionAllocation *function = &allocation->functions[0];
    mutable_assignment(function, 1)->physical_register = 5;
    assert(mir_allocation_validate(module, &pool, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
    mir_allocation_free(allocation);
    allocation = allocate_ok(module, &pool);
    function = &allocation->functions[0];
    mutable_assignment(function, 1)->physical_register = 9;
    assert(mir_allocation_validate(module, &pool, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
    mir_allocation_free(allocation);
    allocation = allocate_ok(module, &pool);
    function = &allocation->functions[0];
    function->assignments[0].vreg = 999;
    assert(mir_allocation_validate(module, &pool, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
    mir_allocation_free(allocation);
    allocation = allocate_ok(module, &pool);
    function = &allocation->functions[0];
    function->assignments[1].vreg = function->assignments[0].vreg;
    assert(mir_allocation_validate(module, &pool, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
    mir_allocation_free(allocation);
    MirRegisterPool empty = {NULL, 0};
    allocation = allocate_ok(module, &empty);
    function = &allocation->functions[0];
    mutable_assignment(function, 3)->spill_slot = mutable_assignment(function, 2)->spill_slot;
    assert(mir_allocation_validate(module, &empty, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_validator_transitive_moves(void){
    /* %0 is redefined after %1 = mov %0, so %0 and %1 interfere
     * and cannot coalesce. %2 = mov %1 is a direct move pair with
     * %1 (may share), but %2 and %0 are only transitively
     * move-connected (via %1) and interfere directly, so sharing
     * between %2 and %0 must stay invalid. */
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *block = hand_block(function, 6);
    hand_instr(block, 0, MIR_CONST_INT, 0, -1, -1);
    block->instructions[0].int_value = 1;
    block->instructions[0].kind = MIR_VALUE_INT;
    hand_instr(block, 1, MIR_MOV, 1, 0, -1);
    block->instructions[1].kind = MIR_VALUE_INT;
    hand_instr(block, 2, MIR_CONST_INT, 0, -1, -1);
    block->instructions[2].int_value = 2;
    block->instructions[2].kind = MIR_VALUE_INT;
    hand_instr(block, 3, MIR_MOV, 2, 1, -1);
    block->instructions[3].kind = MIR_VALUE_INT;
    hand_instr(block, 4, MIR_ADD, 3, 2, 0);
    block->instructions[4].kind = MIR_VALUE_INT;
    hand_instr(block, 5, MIR_RETURN, -1, 3, -1);
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{10, MIR_VALUE_INT}, {11, MIR_VALUE_INT}, {12, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 3};
    MirAllocation *allocation = allocate_ok(module, &pool);
    MirFunctionAllocation *fn = &allocation->functions[0];
    assert(mutable_assignment(fn, 0)->physical_register != mutable_assignment(fn, 1)->physical_register);
    mutable_assignment(fn, 2)->physical_register = mutable_assignment(fn, 0)->physical_register;
    assert(mir_allocation_validate(module, &pool, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
    mir_allocation_free(allocation);
    allocation = allocate_ok(module, &pool);
    fn = &allocation->functions[0];
    mutable_assignment(fn, 2)->physical_register = mutable_assignment(fn, 1)->physical_register;
    assert(mir_allocation_validate(module, &pool, allocation) == MIR_ALLOC_OK);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_invalid_pools_and_inputs(void){
    MirAllocation *out = (MirAllocation *)1;
    MirModule *module = make_straightline();
    MirPhysicalRegister dup_regs[] = {{5, MIR_VALUE_INT}, {5, MIR_VALUE_INT}};
    MirRegisterPool dup_pool = {dup_regs, 2};
    assert(mir_allocate(module, &dup_pool, &out) == MIR_ALLOC_INVALID_POOL);
    assert(out == NULL);
    assert(mir_allocate(module, NULL, &out) == MIR_ALLOC_INVALID_POOL);
    assert(mir_allocate(NULL, &dup_pool, &out) == MIR_ALLOC_INVALID_MODULE);
    MirRegisterPool bad_kind = {dup_regs, 1};
    dup_regs[0].kind = (MirValueKind)999;
    assert(mir_allocate(module, &bad_kind, &out) == MIR_ALLOC_INVALID_POOL);
    assert(mir_allocation_validate(module, &bad_kind, NULL) == MIR_ALLOC_INVALID_POOL);
    assert(mir_allocation_validate(NULL, &bad_kind, NULL) == MIR_ALLOC_INVALID_MODULE);
    assert(strcmp(mir_alloc_status_string(MIR_ALLOC_INVALID_POOL), "invalid pool") == 0);
    assert(mir_alloc_status_string((MirAllocStatus)999) != NULL);
    mir_allocation_free(NULL);
    mir_module_free(module);
}
static void test_disjoint_segments_share(void){
    /* %0 is live in b0 and in b2, with a hole over b1 (a returning
     * branch that defines %2); the hulls overlap but execution
     * segments do not, so one register suffices with no spills. */
    MirModule *module = hand_module(1);
    MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_FLOAT);
    MirBasicBlock *b0 = hand_block(function, 3);
    hand_instr(b0, 0, MIR_CONST_FLOAT, 0, -1, -1);
    b0->instructions[0].float_value = 3.0;
    hand_instr(b0, 1, MIR_CONST_INT, 1, -1, -1);
    b0->instructions[1].int_value = 1;
    b0->instructions[1].kind = MIR_VALUE_INT;
    hand_instr(b0, 2, MIR_BRANCH, -1, 1, -1);
    b0->instructions[2].label_id = 2;
    MirBasicBlock *b1 = hand_block(function, 3);
    hand_instr(b1, 0, MIR_CONST_FLOAT, 2, -1, -1);
    b1->instructions[0].float_value = 4.0;
    hand_instr(b1, 1, MIR_ADD, 3, 2, 2);
    hand_instr(b1, 2, MIR_RETURN, -1, 3, -1);
    MirBasicBlock *b2 = hand_block(function, 2);
    hand_instr(b2, 0, MIR_ADD, 4, 0, 0);
    hand_instr(b2, 1, MIR_RETURN, -1, 4, -1);
    hand_finalize(function);
    MirPhysicalRegister pool_regs[] = {{200, MIR_VALUE_FLOAT}, {201, MIR_VALUE_FLOAT}, {10, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 3};
    MirAllocation *allocation = allocate_ok(module, &pool);
    const MirFunctionAllocation *fn = &allocation->functions[0];
    const MirVRegAssignment *a0 = assignment_of(fn, 0);
    const MirVRegAssignment *a2 = assignment_of(fn, 2);
    assert(a0 != NULL && a2 != NULL);
    assert(a0->location == MIR_LOCATION_REGISTER);
    assert(a2->location == MIR_LOCATION_REGISTER);
    assert(a0->physical_register == a2->physical_register);
    assert(fn->spilled_register_count == 0);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
static void test_validator_sweep_cases(void){
    /* Segments in make_straightline: %0 [0,4), %1 [1,3), %2 [2,4),
     * %3 [3,6), %4 dead definition with hull [4,5). */
    MirModule *module = make_straightline();
    MirPhysicalRegister pool_regs[] = {{5, MIR_VALUE_INT}, {6, MIR_VALUE_INT}, {7, MIR_VALUE_INT}};
    MirRegisterPool pool = {pool_regs, 3};
    /* Known-valid baseline: %0=5 %1=6 %2=7 %3=6 %4=5 (all sharing
     * pairs are segment-disjoint). Each case starts from it. */
    MirAllocation *allocation = allocate_ok(module, &pool);
    MirFunctionAllocation *function = &allocation->functions[0];
    mutable_assignment(function, 0)->physical_register = 5;
    mutable_assignment(function, 1)->physical_register = 6;
    mutable_assignment(function, 2)->physical_register = 7;
    mutable_assignment(function, 3)->physical_register = 6;
    mutable_assignment(function, 4)->physical_register = 5;
    assert(mir_allocation_validate(module, &pool, allocation) == MIR_ALLOC_OK);
    /* Baseline sharing pairs are segment-disjoint. */
    mir_allocation_free(allocation);
    {
        MirPhysicalRegister pool4_regs[] = {{5, MIR_VALUE_INT}, {6, MIR_VALUE_INT}, {7, MIR_VALUE_INT}, {8, MIR_VALUE_INT}};
        MirRegisterPool pool4 = {pool4_regs, 4};
        allocation = allocate_ok(module, &pool4);
        function = &allocation->functions[0];
        mutable_assignment(function, 0)->physical_register = 5;
        mutable_assignment(function, 1)->physical_register = 6;
        mutable_assignment(function, 2)->physical_register = 7;
        mutable_assignment(function, 3)->physical_register = 8;
        mutable_assignment(function, 4)->physical_register = 6;
        /* %1 [1,3) and %4 hull [4,5) are disjoint and share 6. */
        assert(mir_allocation_validate(module, &pool4, allocation) == MIR_ALLOC_OK);
        mir_allocation_free(allocation);
        /* Dead definition clobbering a live value must be rejected:
         * %3 [3,6) overlaps %4 hull [4,5). */
        allocation = allocate_ok(module, &pool4);
        function = &allocation->functions[0];
        mutable_assignment(function, 0)->physical_register = 5;
        mutable_assignment(function, 1)->physical_register = 6;
        mutable_assignment(function, 2)->physical_register = 7;
        mutable_assignment(function, 3)->physical_register = 8;
        mutable_assignment(function, 4)->physical_register = 8;
        assert(mir_allocation_validate(module, &pool4, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
        mir_allocation_free(allocation);
        /* Overlapping live segments sharing a register: %0/%1. */
        allocation = allocate_ok(module, &pool4);
        function = &allocation->functions[0];
        mutable_assignment(function, 0)->physical_register = 5;
        mutable_assignment(function, 1)->physical_register = 5;
        mutable_assignment(function, 2)->physical_register = 7;
        mutable_assignment(function, 3)->physical_register = 8;
        mutable_assignment(function, 4)->physical_register = 6;
        assert(mir_allocation_validate(module, &pool4, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
        mir_allocation_free(allocation);
    }
    /* Spill slots: disjoint pair may share a fresh slot, overlapping
     * pair may not. */
    MirRegisterPool empty = {NULL, 0};
    allocation = allocate_ok(module, &empty);
    function = &allocation->functions[0];
    mutable_assignment(function, 1)->spill_slot = 999;
    mutable_assignment(function, 4)->spill_slot = 999;
    assert(mir_allocation_validate(module, &empty, allocation) == MIR_ALLOC_OK);
    mir_allocation_free(allocation);
    allocation = allocate_ok(module, &empty);
    function = &allocation->functions[0];
    mutable_assignment(function, 0)->spill_slot = 998;
    mutable_assignment(function, 1)->spill_slot = 998;
    assert(mir_allocation_validate(module, &empty, allocation) == MIR_ALLOC_INVALID_ALLOCATION);
    mir_allocation_free(allocation);
    mir_module_free(module);

    /* Move counterparts may share a register even though their
     * segments overlap at the copy (interference-edge check still
     * applies and passes: no edge between move source/dest). */
    module = hand_module(1);
    MirFunction *fn = hand_function(module, 0, "main", MIR_VALUE_INT);
    MirBasicBlock *block = hand_block(fn, 3);
    hand_instr(block, 0, MIR_CONST_INT, 0, -1, -1);
    block->instructions[0].int_value = 7;
    hand_instr(block, 1, MIR_MOV, 1, 0, -1);
    block->instructions[1].kind = MIR_VALUE_INT;
    hand_instr(block, 2, MIR_RETURN, -1, 1, -1);
    hand_finalize(fn);
    MirPhysicalRegister move_pool_regs[] = {{5, MIR_VALUE_INT}, {6, MIR_VALUE_INT}};
    MirRegisterPool move_pool = {move_pool_regs, 2};
    allocation = allocate_ok(module, &move_pool);
    function = &allocation->functions[0];
    mutable_assignment(function, 1)->physical_register =
        mutable_assignment(function, 0)->physical_register;
    assert(mir_allocation_validate(module, &move_pool, allocation) == MIR_ALLOC_OK);
    mir_allocation_free(allocation);
    mir_module_free(module);
}
int main(void){
    test_straightline_spill_choice();
    test_nonoverlapping_share();
    test_empty_pool_spills_and_reuse();
    test_register_classes();
    test_branch_hull_conservative();
    test_disjoint_segments_share();
    test_loop_spill_victim();
    test_unreachable_shares_after_expiry();
    test_lowered_parameters_calls_captures();
    test_large_and_deterministic();
    test_allocation_validator_rejects();
    test_validator_transitive_moves();
    test_validator_sweep_cases();
    test_invalid_pools_and_inputs();
    puts("mir allocation tests passed");
    return 0;
}
