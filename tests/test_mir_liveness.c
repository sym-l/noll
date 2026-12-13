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
static int set_has(const MirRegisterSet *set, int vreg){
    for (size_t i = 0; i < set->register_count; i++){
        if (set->registers[i] == vreg)
            return 1;
    }
    return 0;
}
static void assert_set_eq(const MirRegisterSet *set, const int *expected, size_t count){
    assert(set->register_count == count);
    for (size_t i = 0; i < count; i++)
        assert(set->registers[i] == expected[i]);
}
static const MirRegisterLiveness *reg_of(const MirFunctionLiveness *function, int vreg){
    for (size_t i = 0; i < function->register_count; i++){
        if (function->registers[i].vreg == vreg)
            return &function->registers[i];
    }
    return NULL;
}
static int segment_has(const MirRegisterLiveness *reg, size_t start, size_t end){
    for (size_t i = 0; i < reg->segment_count; i++){
        if (reg->segments[i].start == start && reg->segments[i].end == end)
            return 1;
    }
    return 0;
}
static MirLiveness *analyze_ok(const MirModule *module){
    assert(mir_validate(module) == MIR_VALID_OK);
    MirLiveness *result = NULL;
    assert(mir_liveness_analyze(module, &result) == MIR_LIVENESS_OK);
    assert(result != NULL);
    return result;
}
static void test_straightline_and_dead_definition(void){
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
    MirLiveness *result = analyze_ok(module);
    assert(result->function_count == 1);
    const MirFunctionLiveness *fl = &result->functions[0];
    assert(fl->block_count == 1 && fl->register_count == 5);
    static const int expected_def[] = {0, 1, 2, 3, 4};
    assert_set_eq(&fl->blocks[0].use, NULL, 0);
    assert_set_eq(&fl->blocks[0].def, expected_def, 5);
    assert_set_eq(&fl->blocks[0].live_in, NULL, 0);
    assert_set_eq(&fl->blocks[0].live_out, NULL, 0);
    static const int before_add[] = {0, 1};
    static const int after_mul[] = {3};
    static const int before_return[] = {3};
    assert_set_eq(&fl->blocks[0].instructions[2].live_before, before_add, 2);
    assert_set_eq(&fl->blocks[0].instructions[3].live_after, after_mul, 1);
    assert_set_eq(&fl->blocks[0].instructions[5].live_before, before_return, 1);
    const MirRegisterLiveness *r0 = reg_of(fl, 0);
    assert(r0 && r0->has_definition && r0->first_definition == 0);
    assert(r0->has_use && r0->last_use == 3);
    assert(segment_has(r0, 0, 4));
    const MirRegisterLiveness *r1 = reg_of(fl, 1);
    assert(r1 && r1->first_definition == 1 && r1->last_use == 2);
    assert(segment_has(r1, 1, 3));
    const MirRegisterLiveness *r3 = reg_of(fl, 3);
    assert(r3 && r3->first_definition == 3 && r3->last_use == 5);
    assert(segment_has(r3, 3, 6));
    const MirRegisterLiveness *dead = reg_of(fl, 4);
    assert(dead && dead->has_definition && dead->first_definition == 4);
    assert(!dead->has_use && dead->segment_count == 0);
    mir_liveness_free(result);
    mir_module_free(module);
}
static void test_branch_merge(void){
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
    MirLiveness *result = analyze_ok(module);
    const MirFunctionLiveness *fl = &result->functions[0];
    assert(fl->block_count == 4);
    static const int both[] = {0, 1};
    static const int only1[] = {1};
    static const int def0[] = {0, 1};
    assert_set_eq(&fl->blocks[0].use, NULL, 0);
    assert_set_eq(&fl->blocks[0].def, def0, 2);
    assert_set_eq(&fl->blocks[0].live_out, both, 2);
    assert_set_eq(&fl->blocks[1].use, both, 2);
    assert_set_eq(&fl->blocks[1].def, only1, 1);
    assert_set_eq(&fl->blocks[1].live_in, both, 2);
    assert_set_eq(&fl->blocks[1].live_out, only1, 1);
    assert_set_eq(&fl->blocks[2].live_in, both, 2);
    assert_set_eq(&fl->blocks[2].live_out, only1, 1);
    assert_set_eq(&fl->blocks[3].use, only1, 1);
    assert_set_eq(&fl->blocks[3].live_in, only1, 1);
    assert_set_eq(&fl->blocks[3].live_out, NULL, 0);
    const MirRegisterLiveness *r1 = reg_of(fl, 1);
    assert(r1 && r1->segment_count == 4);
    assert(segment_has(r1, 1, 3));
    assert(segment_has(r1, 3, 5));
    assert(segment_has(r1, 5, 7));
    assert(segment_has(r1, 7, 8));
    mir_liveness_free(result);
    mir_module_free(module);
}
static void test_loop_back_edge(void){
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
    MirLiveness *result = analyze_ok(module);
    const MirFunctionLiveness *fl = &result->functions[0];
    static const int both[] = {0, 1};
    static const int only0[] = {0};
    static const int header_def[] = {2};
    static const int body_def[] = {0, 3};
    assert_set_eq(&fl->blocks[1].use, both, 2);
    assert_set_eq(&fl->blocks[1].def, header_def, 1);
    assert_set_eq(&fl->blocks[1].live_in, both, 2);
    assert_set_eq(&fl->blocks[1].live_out, both, 2);
    assert_set_eq(&fl->blocks[2].use, only0, 1);
    assert_set_eq(&fl->blocks[2].live_in, only0, 1);
    assert_set_eq(&fl->blocks[3].use, only0, 1);
    assert_set_eq(&fl->blocks[3].def, body_def, 2);
    assert_set_eq(&fl->blocks[3].live_in, both, 2);
    assert_set_eq(&fl->blocks[3].live_out, both, 2);
    const MirRegisterLiveness *r0 = reg_of(fl, 0);
    assert(r0 && r0->first_definition == 0 && r0->last_use == 7);
    assert(r0->segment_count >= 3);
    const MirRegisterLiveness *r1 = reg_of(fl, 1);
    assert(r1 && r1->segment_count >= 2);
    mir_liveness_free(result);
    mir_module_free(module);
}
static void test_unreachable_block(void){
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
    MirLiveness *result = analyze_ok(module);
    const MirFunctionLiveness *fl = &result->functions[0];
    static const int def1[] = {1};
    assert_set_eq(&fl->blocks[1].def, def1, 1);
    assert_set_eq(&fl->blocks[1].live_in, NULL, 0);
    assert_set_eq(&fl->blocks[1].live_out, NULL, 0);
    assert_set_eq(&fl->blocks[1].instructions[0].live_before, NULL, 0);
    assert_set_eq(&fl->blocks[1].instructions[0].live_after, NULL, 0);
    const MirRegisterLiveness *r1 = reg_of(fl, 1);
    assert(r1 && r1->has_definition && r1->first_definition == 2);
    assert(r1->segment_count == 0);
    mir_liveness_free(result);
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
static void test_parameters_calls_and_recursion(void){
    MirModule *mir = lower_mir("{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(5) }");
    assert(mir->function_count == 2);
    MirLiveness *result = analyze_ok(mir);
    assert(result->function_count == 2);
    assert(result->functions[0].function_id == mir->functions[0].id);
    assert(result->functions[1].function_id == mir->functions[1].id);
    size_t fact_index = mir_function_index(mir, "fact");
    const MirFunctionLiveness *fact = &result->functions[fact_index];
    int param_vreg = mir->functions[fact_index].parameters[0].vreg;
    const MirRegisterLiveness *param = reg_of(fact, param_vreg);
    assert(param && param->has_definition && param->first_definition == -1);
    assert(param->has_use);
    assert(set_has(&fact->blocks[0].live_in, param_vreg));
    assert(param->segment_count >= 1);
    assert(param->segments[0].start == mir->functions[fact_index].blocks[0].start_index);
    size_t main_index = mir_function_index(mir, "main");
    const MirFunction *main_fn = &mir->functions[main_index];
    const MirFunctionLiveness *main_live = &result->functions[main_index];
    int saw_call_arg_live = 0;
    for (size_t b = 0; b < main_fn->block_count; b++){
        for (size_t i = 0; i < main_fn->blocks[b].instruction_count; i++){
            const MirInstruction *instruction = &main_fn->blocks[b].instructions[i];
            if (instruction->op == MIR_CALL && instruction->argument_count){
                assert(set_has(&main_live->blocks[b].instructions[i].live_before, instruction->arguments[0]));
                saw_call_arg_live = 1;
            }
        }
    }
    assert(saw_call_arg_live);
    mir_liveness_free(result);
    mir_module_free(mir);
}
static void test_captures_and_slots(void){
    MirModule *mir = lower_mir("{ let c = 0; fn inc() { c = c + 1; return c } inc() + inc() }");
    size_t inc_index = mir_function_index(mir, "inc");
    const MirFunction *inc = &mir->functions[inc_index];
    assert(inc->capture_count == 1);
    MirLiveness *result = analyze_ok(mir);
    assert(result->function_count == mir->function_count);
    const MirFunctionLiveness *inc_live = &result->functions[inc_index];
    assert(inc_live->register_count > 0);
    int saw_capture_load_result_used = 0;
    for (size_t b = 0; b < inc->block_count; b++){
        for (size_t i = 0; i < inc->blocks[b].instruction_count; i++){
            const MirInstruction *instruction = &inc->blocks[b].instructions[i];
            if (instruction->op == MIR_LOAD && instruction->slot_id == inc->captures[0].slot_id){
                const MirRegisterLiveness *reg = reg_of(inc_live, instruction->destination);
                assert(reg && reg->has_definition && reg->has_use);
                saw_capture_load_result_used = 1;
            }
        }
    }
    assert(saw_capture_load_result_used);
    mir_liveness_free(result);
    mir_module_free(mir);
}
static void assert_results_equal(const MirLiveness *a, const MirLiveness *b){
    assert(a->function_count == b->function_count);
    for (size_t f = 0; f < a->function_count; f++){
        const MirFunctionLiveness *fa = &a->functions[f];
        const MirFunctionLiveness *fb = &b->functions[f];
        assert(fa->function_id == fb->function_id && fa->register_count == fb->register_count && fa->block_count == fb->block_count);
        for (size_t r = 0; r < fa->register_count; r++){
            assert(fa->registers[r].vreg == fb->registers[r].vreg);
            assert(fa->registers[r].segment_count == fb->registers[r].segment_count);
            for (size_t s = 0; s < fa->registers[r].segment_count; s++){
                assert(fa->registers[r].segments[s].start == fb->registers[r].segments[s].start);
                assert(fa->registers[r].segments[s].end == fb->registers[r].segments[s].end);
            }
        }
        for (size_t blk = 0; blk < fa->block_count; blk++){
            assert(fa->blocks[blk].use.register_count == fb->blocks[blk].use.register_count);
            assert(fa->blocks[blk].def.register_count == fb->blocks[blk].def.register_count);
            assert(fa->blocks[blk].live_in.register_count == fb->blocks[blk].live_in.register_count);
            assert(fa->blocks[blk].live_out.register_count == fb->blocks[blk].live_out.register_count);
        }
    }
}
static void test_large_register_sets_and_determinism(void){
    char source[65536];
    strcpy(source, "{ let x0 = 0; ");
    for (int i = 1; i < 400; i++){
        char part[64];
        snprintf(part, sizeof(part), "let x%d = x%d + 1; ", i, i - 1);
        strcat(source, part);
    }
    strcat(source, "x399 }");
    MirModule *mir = lower_mir(source);
    MirLiveness *first = analyze_ok(mir);
    MirLiveness *second = analyze_ok(mir);
    assert(first->functions[0].register_count > 1000);
    assert_results_equal(first, second);
    mir_liveness_free(first);
    mir_liveness_free(second);
    mir_module_free(mir);
}
static void test_invalid_inputs(void){
    MirLiveness *out = (MirLiveness *)1;
    assert(mir_liveness_analyze(NULL, &out) == MIR_LIVENESS_INVALID_MODULE);
    assert(out == NULL);
    MirModule *empty = hand_module(0);
    MirLiveness *result = analyze_ok(empty);
    assert(result->function_count == 0);
    mir_liveness_free(result);
    mir_module_free(empty);
    MirModule *no_blocks = hand_module(1);
    hand_function(no_blocks, 0, "main", MIR_VALUE_FLOAT);
    out = (MirLiveness *)1;
    assert(mir_liveness_analyze(no_blocks, &out) == MIR_LIVENESS_INVALID_MIR);
    assert(out == NULL);
    mir_module_free(no_blocks);
    MirModule *mir = lower_mir("{ let x = 1; x + 1 }");
    MirInstruction *instruction = NULL;
    for (size_t b = 0; b < mir->functions[0].block_count && !instruction; b++){
        for (size_t i = 0; i < mir->functions[0].blocks[b].instruction_count && !instruction; i++){
            if (mir->functions[0].blocks[b].instructions[i].op == MIR_RETURN)
                instruction = &mir->functions[0].blocks[b].instructions[i];
        }
    }
    assert(instruction != NULL);
    instruction->source1 = 9999;
    out = (MirLiveness *)1;
    assert(mir_liveness_analyze(mir, &out) == MIR_LIVENESS_INVALID_MIR);
    assert(out == NULL);
    mir_module_free(mir);
    assert(strcmp(mir_liveness_status_string(MIR_LIVENESS_INVALID_MIR), "invalid MIR") == 0);
    assert(mir_liveness_status_string((MirLivenessStatus)999) != NULL);
    mir_liveness_free(NULL);
}
/* --- Differential reference test (Round 7) --- */
typedef struct {
    uint32_t before;
    uint32_t after;
} RefInstrLive;
static uint32_t ref_def_mask(const MirInstruction *instruction){
    switch (instruction->op){
    case MIR_CONST_INT: case MIR_CONST_FLOAT: case MIR_MOV: case MIR_LOAD:
    case MIR_NEG: case MIR_NOT: case MIR_ADD: case MIR_SUB: case MIR_MUL:
    case MIR_DIV: case MIR_MOD: case MIR_POW: case MIR_CMP: case MIR_AND:
    case MIR_OR: case MIR_FTOI: case MIR_ITOF: case MIR_BTOI: case MIR_ITOB:
    case MIR_TRUNC32: case MIR_TRUNC: case MIR_ADDR: case MIR_LOAD_MEM:
    case MIR_CALL: case MIR_FUNC_ADDR: case MIR_STR_ADDR: case MIR_PHI:
    case MIR_INDIRECT_CALL:
        return instruction->destination >= 0 ? (1u << instruction->destination) : 0;
    default:
        return 0;
    }
}
static uint32_t ref_use_mask(const MirInstruction *instruction){
    uint32_t mask = 0;
    switch (instruction->op){
    case MIR_MOV: case MIR_STORE: case MIR_NEG: case MIR_NOT: case MIR_FTOI:
    case MIR_ITOF: case MIR_BTOI: case MIR_ITOB: case MIR_TRUNC32: case MIR_TRUNC:
    case MIR_LOAD_MEM: case MIR_BRANCH: case MIR_RETURN:
        if (instruction->source1 >= 0) mask |= 1u << instruction->source1;
        break;
    case MIR_CALL:
        for (size_t a = 0; a < instruction->argument_count; a++)
            if (instruction->arguments[a] >= 0) mask |= 1u << instruction->arguments[a];
        break;
    case MIR_INDIRECT_CALL:
        if (instruction->source1 >= 0) mask |= 1u << instruction->source1;
        for (size_t a = 0; a < instruction->argument_count; a++)
            if (instruction->arguments[a] >= 0) mask |= 1u << instruction->arguments[a];
        break;
    case MIR_PHI:
        break;
    default:
        if (instruction->source1 >= 0) mask |= 1u << instruction->source1;
        if (instruction->source2 >= 0) mask |= 1u << instruction->source2;
        break;
    }
    return mask;
}
static void assert_mask_eq(const MirRegisterSet *set, uint32_t mask){
    size_t expected_count = 0;
    for (int v = 0; v < 32; v++)
        if (mask & (1u << v)) expected_count++;
    assert(set->register_count == expected_count);
    size_t k = 0;
    for (int v = 0; v < 32; v++){
        if (mask & (1u << v)){
            assert(set->registers[k++] == v);
        }
    }
}
/* Naive instruction-level fixpoint reference, independent of the
 * block-level algorithm under test. Generated cases use vreg ids
 * below 32, no parameters and no phis. */
static void check_against_reference(const MirFunction *function, const MirFunctionLiveness *fl){
    size_t nb = function->block_count;
    RefInstrLive *ref = calloc(nb * 64, sizeof(*ref));
    assert(ref != NULL);
    /* reachable via successors */
    unsigned char reachable[64];
    memset(reachable, 0, sizeof(reachable));
    size_t stack[64];
    size_t depth = 0;
    reachable[0] = 1;
    stack[depth++] = 0;
    while (depth){
        size_t cur = stack[--depth];
        const MirBasicBlock *blk = &function->blocks[cur];
        for (size_t s = 0; s < blk->successor_count; s++){
            size_t t = (size_t)blk->successor_ids[s];
            if (!reachable[t]){ reachable[t] = 1; stack[depth++] = t; }
        }
    }
    int changed = 1;
    while (changed){
        changed = 0;
        for (size_t bb = nb; bb-- > 0;){
            if (!reachable[bb]) continue;
            const MirBasicBlock *blk = &function->blocks[bb];
            for (size_t ii = blk->instruction_count; ii-- > 0;){
                size_t idx = bb * 64 + ii;
                uint32_t after = 0;
                if (ii + 1 == blk->instruction_count){
                    for (size_t s = 0; s < blk->successor_count; s++){
                        size_t t = (size_t)blk->successor_ids[s];
                        if (!reachable[t]) continue;
                        const MirBasicBlock *tb = &function->blocks[t];
                        if (tb->instruction_count)
                            after |= ref[t * 64].before;
                        size_t pi = 0;
                        int found = 0;
                        for (size_t q = 0; q < tb->predecessor_count; q++)
                            if (tb->predecessor_ids[q] == blk->id){ pi = q; found = 1; }
                        if (found){
                            for (size_t k = 0; k < tb->instruction_count; k++){
                                const MirInstruction *phi = &tb->instructions[k];
                                if (phi->op != MIR_PHI) break;
                                if (pi < phi->argument_count && phi->arguments[pi] >= 0)
                                    after |= 1u << phi->arguments[pi];
                            }
                        }
                    }
                } else {
                    after = ref[bb * 64 + ii + 1].before;
                }
                uint32_t before = ref_use_mask(&blk->instructions[ii]) |
                    (after & ~ref_def_mask(&blk->instructions[ii]));
                if (before != ref[idx].before || after != ref[idx].after){
                    ref[idx].before = before;
                    ref[idx].after = after;
                    changed = 1;
                }
            }
        }
    }
    for (size_t bb = 0; bb < nb; bb++){
        const MirBasicBlock *blk = &function->blocks[bb];
        uint32_t defmask = 0;
        uint32_t usemask = 0;
        uint32_t seen_def = 0;
        for (size_t i = 0; i < blk->instruction_count; i++){
            usemask |= ref_use_mask(&blk->instructions[i]) & ~seen_def;
            seen_def |= ref_def_mask(&blk->instructions[i]);
            defmask |= ref_def_mask(&blk->instructions[i]);
        }
        assert_mask_eq(&fl->blocks[bb].def, defmask);
        assert_mask_eq(&fl->blocks[bb].use, usemask);
        if (reachable[bb] && blk->instruction_count){
            assert_mask_eq(&fl->blocks[bb].live_in, ref[bb * 64].before);
            assert_mask_eq(&fl->blocks[bb].live_out, ref[bb * 64 + blk->instruction_count - 1].after);
            for (size_t i = 0; i < blk->instruction_count; i++){
                assert_mask_eq(&fl->blocks[bb].instructions[i].live_before, ref[bb * 64 + i].before);
                assert_mask_eq(&fl->blocks[bb].instructions[i].live_after, ref[bb * 64 + i].after);
            }
        } else {
            assert(fl->blocks[bb].live_in.register_count == 0);
            assert(fl->blocks[bb].live_out.register_count == 0);
        }
    }
    for (int v = 0; v < 16; v++){
        const MirRegisterLiveness *reg = reg_of(fl, v);
        if (!reg) continue;
        /* reference segments: runs of positions in reachable blocks
         * where v is in before|after (per-block runs, as specified) */
        typedef struct { size_t s, e; } Seg;
        Seg expected[256];
        size_t exp_count = 0;
        for (size_t bb = 0; bb < nb; bb++){
            if (!reachable[bb]) continue;
            const MirBasicBlock *blk = &function->blocks[bb];
            int active = 0;
            size_t run_start = 0;
            for (size_t i = 0; i < blk->instruction_count; i++){
                size_t pos = blk->start_index + i;
                int live = (ref[bb * 64 + i].before | ref[bb * 64 + i].after) & (1u << v);
                if (live && !active){ active = 1; run_start = pos; }
                if (!live && active){
                    active = 0;
                    assert(exp_count < 256);
                    expected[exp_count].s = run_start;
                    expected[exp_count].e = pos;
                    exp_count++;
                }
            }
            if (active){
                assert(exp_count < 256);
                expected[exp_count].s = run_start;
                expected[exp_count].e = blk->start_index + blk->instruction_count;
                exp_count++;
            }
        }
        assert(reg->segment_count == exp_count);
        for (size_t s = 0; s < exp_count; s++){
            assert(reg->segments[s].start == expected[s].s);
            assert(reg->segments[s].end == expected[s].e);
        }
    }
    free(ref);
}
static unsigned ref_rand(unsigned *state){
    *state = *state * 1664525u + 1013904223u;
    return (*state >> 16) & 0x7fff;
}
static void test_differential_reference(void){
    unsigned seed = 1234567u;
    for (int iter = 0; iter < 300; iter++){
        int nvreg = 3 + (int)(ref_rand(&seed) % 5); /* 3..7 */
        MirModule *module = hand_module(1);
        MirFunction *function = hand_function(module, 0, "main", MIR_VALUE_INT);
        int branchy = iter % 2;
        int defined[16];
        int ndefined = 0;
        if (!branchy){
            int nops = 2 + (int)(ref_rand(&seed) % 10);
            MirBasicBlock *block = hand_block(function, (size_t)nops + 2);
            int idx = 0;
            /* first op defines a register so uses are always defined */
            int first = (int)(ref_rand(&seed) % (unsigned)nvreg);
            hand_instr(block, idx, MIR_CONST_INT, first, -1, -1);
            defined[ndefined++] = first;
            idx++;
            for (int k = 0; k < nops; k++){
                int dest = (int)(ref_rand(&seed) % (unsigned)nvreg);
                int src1 = defined[ref_rand(&seed) % (unsigned)ndefined];
                unsigned pick = ref_rand(&seed) % 4;
                if (pick == 0){
                    hand_instr(block, idx, MIR_CONST_INT, dest, -1, -1);
                } else if (pick == 1){
                    int src2 = defined[ref_rand(&seed) % (unsigned)ndefined];
                    hand_instr(block, idx, MIR_ADD, dest, src1, src2);
                    block->instructions[idx].kind = MIR_VALUE_INT;
                } else if (pick == 2){
                    hand_instr(block, idx, MIR_MOV, dest, src1, -1);
                } else {
                    hand_instr(block, idx, MIR_MUL, dest, src1, src1);
                    block->instructions[idx].kind = MIR_VALUE_INT;
                }
                int known = 0;
                for (int d = 0; d < ndefined; d++) if (defined[d] == dest) known = 1;
                if (!known) defined[ndefined++] = dest;
                idx++;
            }
            int last_src = defined[ref_rand(&seed) % (unsigned)ndefined];
            hand_instr(block, idx, MIR_RETURN, -1, last_src, -1);
        } else {
            MirBasicBlock *b0 = hand_block(function, 4);
            int v0 = (int)(ref_rand(&seed) % (unsigned)nvreg);
            int v1 = (int)(ref_rand(&seed) % (unsigned)nvreg);
            hand_instr(b0, 0, MIR_CONST_INT, v0, -1, -1);
            hand_instr(b0, 1, MIR_CONST_INT, v1, -1, -1);
            defined[ndefined++] = v0;
            if (v1 != v0) defined[ndefined++] = v1;
            hand_instr(b0, 2, MIR_ADD, v0, v0, v1);
            b0->instructions[2].kind = MIR_VALUE_INT;
            hand_instr(b0, 3, MIR_BRANCH, -1, v0, -1);
            b0->instructions[3].label_id = 2;
            MirBasicBlock *b1 = hand_block(function, 3);
            int w1 = defined[ref_rand(&seed) % (unsigned)ndefined];
            hand_instr(b1, 0, MIR_MUL, v1, w1, w1);
            b1->instructions[0].kind = MIR_VALUE_INT;
            hand_instr(b1, 1, MIR_CONST_INT, v0, -1, -1);
            hand_instr(b1, 2, MIR_JUMP, -1, -1, -1);
            b1->instructions[2].label_id = 3;
            MirBasicBlock *b2 = hand_block(function, 3);
            int w2 = defined[ref_rand(&seed) % (unsigned)ndefined];
            hand_instr(b2, 0, MIR_ADD, v0, w2, v1);
            b2->instructions[0].kind = MIR_VALUE_INT;
            hand_instr(b2, 1, MIR_MOV, v1, w2, -1);
            hand_instr(b2, 2, MIR_JUMP, -1, -1, -1);
            b2->instructions[2].label_id = 3;
            MirBasicBlock *b3 = hand_block(function, 2);
            hand_instr(b3, 0, MIR_ADD, v0, v0, v1);
            b3->instructions[0].kind = MIR_VALUE_INT;
            hand_instr(b3, 1, MIR_RETURN, -1, v0, -1);
        }
        hand_finalize(function);
        MirLiveness *result = analyze_ok(module);
        check_against_reference(function, &result->functions[0]);
        mir_liveness_free(result);
        mir_module_free(module);
    }
}

int main(void){
    test_straightline_and_dead_definition();
    test_branch_merge();
    test_loop_back_edge();
    test_unreachable_block();
    test_parameters_calls_and_recursion();
    test_captures_and_slots();
    test_large_register_sets_and_determinism();
    test_differential_reference();
    test_invalid_inputs();
    puts("mir liveness tests passed");
    return 0;
}
