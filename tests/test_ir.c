#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "parser.h"
#include "tokenizer.h"
#include "ast.h"
#include "ir.h"
#include "ir_lower.h"
#include "eval.h"
#include "environment.h"
#include "semantic.h"
static Stmt *parse_stmt(const char *source){
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Stmt *stmt = parser_parse_statement(&parser);
    assert(stmt != NULL);
    assert(parser.current.kind == TOKEN_EOF);
    return stmt;
}
static IrModule *lower_ok(const char *source){
    Stmt *stmt = parse_stmt(source);
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    assert(module != NULL);
    stmt_free(stmt);
    return module;
}
static const IrFunction *find_function(const IrModule *module, const char *name){
    for (size_t i = 0; i < module->function_count; i++){
        if (strcmp(module->functions[i].name, name) == 0)
            return &module->functions[i];
    }
    return NULL;
}
static size_t count_op(const IrFunction *function, IrOp op){
    size_t count = 0;
    for (size_t i = 0; i < function->instruction_count; i++){
        if (function->instructions[i].op == op)
            count++;
    }
    return count;
}
static char *printed(const IrModule *module){
    FILE *file = tmpfile();
    assert(file != NULL);
    ir_print(file, module);
    rewind(file);
    size_t capacity = 256;
    size_t length = 0;
    char *buffer = malloc(capacity);
    assert(buffer != NULL);
    size_t n;
    while ((n = fread(buffer + length, 1, capacity - length - 1, file)) > 0){
        length += n;
        if (capacity - length < 2){
            capacity *= 2;
            char *next = realloc(buffer, capacity);
            assert(next != NULL);
            buffer = next;
        }
    }
    buffer[length] = '\0';
    fclose(file);
    return buffer;
}
static void test_module_construction(void){
    IrModule *module = ir_module_new();
    assert(module != NULL);
    assert(module->function_count == 0);
    ir_module_free(module);
    ir_module_free(NULL);
}
static void test_constant_lowering(void){
    IrModule *module = lower_ok("let x = 10");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(main_fn->instruction_count >= 2);
    assert(main_fn->instructions[0].op == IR_CONST);
    assert(main_fn->instructions[0].destination == 0);
    assert(main_fn->instructions[0].constant_value == 0.0);
    assert(main_fn->instructions[1].op == IR_CONST);
    assert(main_fn->instructions[1].destination == 1);
    assert(main_fn->instructions[1].constant_value == 10.0);
    assert(main_fn->instructions[2].op == IR_DECLARE);
    char *text = printed(module);
    assert(strstr(text, "%1 = const 10") != NULL);
    assert(strstr(text, "declare x#0, %1") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_arithmetic_lowering(void){
    IrModule *module = lower_ok("{ let x = 1; let y = 2; let z = x + y * 2 }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(count_op(main_fn, IR_CONST) == 5);
    assert(count_op(main_fn, IR_BINARY) == 2);
    assert(main_fn->instructions[6].op == IR_LOAD);
    assert(strcmp(main_fn->instructions[6].name, "x") == 0);
    assert(main_fn->instructions[9].op == IR_BINARY);
    assert(main_fn->instructions[9].binary_op == BINARY_MUL);
    assert(main_fn->instructions[10].op == IR_BINARY);
    assert(main_fn->instructions[10].binary_op == BINARY_ADD);
    char *text = printed(module);
    assert(strstr(text, "%6 = * %4, %5") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_task_example_program(void){
    IrModule *module = lower_ok("{ let x = 10; let y = 20; let z = x + y * 2; z }");
    char *text = printed(module);
    assert(strstr(text, "function main#0():") != NULL);
    assert(strstr(text, "%1 = const 10") != NULL);
    assert(strstr(text, "%2 = const 20") != NULL);
    assert(strstr(text, "declare z#") != NULL);
    assert(strstr(text, "return %") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_comparison_lowering(void){
    IrModule *module = lower_ok("{ let x = 1; x < 2 == true }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(count_op(main_fn, IR_BINARY) >= 2);
    char *text = printed(module);
    assert(strstr(text, "<") != NULL);
    assert(strstr(text, "==") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_unary_lowering(void){
    IrModule *module = lower_ok("{ let x = -5; let y = !x; y }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    /* Negation of the constant 5 folds to an exact const at
     * lowering (Round 8 literal-precision fix); only !x remains
     * a unary instruction. */
    assert(count_op(main_fn, IR_UNARY) == 1);
    char *text = printed(module);
    assert(strstr(text, "! %") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_logical_short_circuit_lowering(void){
    IrModule *module = lower_ok("{ let a = true && false; let b = true || false; a }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(count_op(main_fn, IR_BRANCH) == 2);
    assert(count_op(main_fn, IR_JUMP) >= 2);
    assert(count_op(main_fn, IR_LABEL) >= 6);
    char *text = printed(module);
    assert(strstr(text, "branch %") != NULL);
    assert(strstr(text, "&&") != NULL);
    assert(strstr(text, "||") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_load_store_assign(void){
    IrModule *module = lower_ok("{ let x = 1; x = x + 1; x }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(count_op(main_fn, IR_LOAD) == 2);
    assert(count_op(main_fn, IR_DECLARE) == 1);
    assert(count_op(main_fn, IR_STORE) == 1);
    ir_module_free(module);
}
static void test_if_lowering(void){
    IrModule *module = lower_ok("{ let x = 1; if (x > 0) { 10 } else { 20 } }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(count_op(main_fn, IR_BRANCH) == 1);
    assert(count_op(main_fn, IR_JUMP) == 2);
    assert(count_op(main_fn, IR_LABEL) == 3);
    ir_module_free(module);
    module = lower_ok("if (true) { 1 }");
    main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_JUMP) == 2);
    assert(count_op(main_fn, IR_LABEL) == 3);
    ir_module_free(module);
}
static void test_while_lowering(void){
    IrModule *module = lower_ok("{ let i = 0; while (i < 3) { i = i + 1 } i }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(count_op(main_fn, IR_LABEL) == 3);
    assert(count_op(main_fn, IR_BRANCH) == 1);
    assert(count_op(main_fn, IR_JUMP) == 2);
    char *text = printed(module);
    assert(strstr(text, "L0:") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_return_lowering(void){
    IrModule *module = lower_ok("fn f() { return 42 }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_RETURN) >= 1);
    assert(fn->instructions[fn->instruction_count - 2].op == IR_RETURN || fn->instructions[0].op == IR_CONST);
    char *text = printed(module);
    assert(strstr(text, "return %0") != NULL);
    free(text);
    ir_module_free(module);
    module = lower_ok("{ return }");
    char *bare = printed(module);
    assert(strstr(bare, "return %") != NULL);
    free(bare);
    ir_module_free(module);
}
static void test_function_definitions_and_calls(void){
    IrModule *module = lower_ok("{ fn add(a, b) { return a + b } add(1, 2) }");
    assert(module->function_count == 2);
    const IrFunction *add = find_function(module, "add");
    assert(add != NULL);
    assert(add->parameter_count == 2);
    assert(strcmp(add->parameters[0], "a") == 0);
    assert(strcmp(add->parameters[1], "b") == 0);
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_CALL) == 1);
    ir_module_free(module);
}
static void test_recursive_function_lowering(void){
    IrModule *module = lower_ok("fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) }");
    const IrFunction *fact = find_function(module, "fact");
    assert(fact != NULL);
    assert(count_op(fact, IR_CALL) == 1);
    assert(count_op(fact, IR_RETURN) >= 2);
    ir_module_free(module);
}
static void test_unique_temporaries(void){
    IrModule *module = lower_ok("{ let a = 1 + 2; let b = a * 3 + 4; b }");
    const IrFunction *main_fn = find_function(module, "main");
    bool seen[64] = {0};
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        int d = main_fn->instructions[i].destination;
        if (d > 0){
            assert(d < 64 && !seen[d]);
            seen[d] = true;
        }
    }
    ir_module_free(module);
}
static void test_deterministic_repeated_lowering(void){
    Stmt *stmt = parse_stmt("{ let x = 1; while (x < 3) { if (x == 2) { x = 9 } x = x + 1 } }");
    IrModule *a = NULL;
    IrModule *b = NULL;
    assert(ir_lower_statement(stmt, &a) == IR_LOWER_OK);
    assert(ir_lower_statement(stmt, &b) == IR_LOWER_OK);
    char *ta = printed(a);
    char *tb = printed(b);
    assert(strcmp(ta, tb) == 0);
    free(ta);
    free(tb);
    ir_module_free(a);
    ir_module_free(b);
    stmt_free(stmt);
}
static void test_invalid_ast_lowering(void){
    IrModule *module = (IrModule *)1;
    assert(ir_lower_statement(NULL, &module) == IR_LOWER_INVALID_AST);
    assert(module == NULL);
    assert(ir_lower_statement(NULL, NULL) == IR_LOWER_INVALID_AST);
    Stmt *bad = stmt_expression(expr_number("12x", 3));
    assert(bad != NULL);
    assert(ir_lower_statement(bad, &module) == IR_LOWER_INVALID_AST);
    assert(module == NULL);
    stmt_free(bad);
    Stmt *unknown = stmt_expression(expr_number("1", 1));
    assert(unknown != NULL);
    unknown->kind = (StmtKind)99;
    assert(ir_lower_statement(unknown, &module) == IR_LOWER_UNSUPPORTED);
    assert(module == NULL);
    unknown->kind = STMT_EXPRESSION;
    stmt_free(unknown);
}
static void test_partial_lowering_failure(void){
    Stmt **stmts = calloc(2, sizeof(*stmts));
    assert(stmts != NULL);
    stmts[0] = stmt_expression(expr_number("1", 1));
    stmts[1] = stmt_expression(expr_number("bad", 3));
    assert(stmts[0] != NULL && stmts[1] != NULL);
    Stmt *block = stmt_block(stmts, 2);
    assert(block != NULL);
    IrModule *module = (IrModule *)1;
    assert(ir_lower_statement(block, &module) == IR_LOWER_INVALID_AST);
    assert(module == NULL);
    stmt_free(block);
}
static void test_ast_not_modified_by_lowering(void){
    Stmt *stmt = parse_stmt("{ let x = 2; x * 21 }");
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    assert(stmt->kind == STMT_BLOCK);
    assert(stmt->as.block.statement_count == 2);
    Environment env;
    double result = 0;
    environment_init(&env);
    assert(eval_statement(stmt, &env, &result) == EVAL_OK && result == 42);
    environment_free(&env);
    ir_module_free(module);
    stmt_free(stmt);
}
static void test_empty_block_and_function(void){
    IrModule *module = lower_ok("{}");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(count_op(main_fn, IR_RETURN) == 1);
    ir_module_free(module);
    module = lower_ok("fn f() { }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_CONST) == 2);
    assert(count_op(fn, IR_RETURN) == 1);
    ir_module_free(module);
}
static void test_nested_function_lowering(void){
    IrModule *module = lower_ok("fn outer() { fn inner(x) { return x + 1 } return inner(41) }");
    assert(module->function_count == 3);
    assert(find_function(module, "main") != NULL);
    assert(find_function(module, "outer") != NULL);
    assert(find_function(module, "inner") != NULL);
    ir_module_free(module);
}
static void test_expression_bodied_function(void){
    IrModule *module = lower_ok("fn square(x) = x ^ 2");
    const IrFunction *fn = find_function(module, "square");
    assert(fn != NULL);
    assert(count_op(fn, IR_BINARY) == 1);
    assert(count_op(fn, IR_RETURN) == 1);
    ir_module_free(module);
}
static void test_printer_format(void){
    IrModule *module = lower_ok("42");
    char *text = printed(module);
    assert(strcmp(text, "function main#0():\n    %0 = const 0\n    %1 = const 42\n    %0 = mov %1\n    return %0\n") == 0);
    free(text);
    ir_module_free(module);
}
static void test_status_strings(void){
    assert(strcmp(ir_lower_status_string(IR_LOWER_OK), "ok") == 0);
    assert(strcmp(ir_lower_status_string(IR_LOWER_INVALID_AST), "invalid AST") == 0);
    assert(strcmp(ir_lower_status_string(IR_LOWER_UNSUPPORTED), "unsupported construct") == 0);
    assert(strcmp(ir_lower_status_string(IR_LOWER_OUT_OF_MEMORY), "out of memory") == 0);
}
static void test_manual_ir_construction(void){
    IrModule *module = ir_module_new();
    assert(module != NULL);
    IrFunction *fn = calloc(1, sizeof(*fn));
    IrInstruction *instructions = calloc(2, sizeof(*instructions));
    assert(fn != NULL && instructions != NULL);
    fn->name = malloc(5);
    assert(fn->name != NULL);
    memcpy(fn->name, "main", 5);
    fn->instructions = instructions;
    fn->instruction_count = 2;
    instructions[0].op = IR_CONST;
    instructions[0].destination = 0;
    instructions[0].constant_value = 7.0;
    instructions[1].op = IR_RETURN;
    instructions[1].source1 = 0;
    IrFunction *functions = calloc(1, sizeof(*functions));
    assert(functions != NULL);
    functions[0] = *fn;
    free(fn);
    module->functions = functions;
    module->function_count = 1;
    char *text = printed(module);
    assert(strstr(text, "%0 = const 7") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_temps_restart_per_function(void){
    IrModule *module = lower_ok("{ fn f() { return 1 + 2 } fn g() { return 3 + 4 } f() }");
    const IrFunction *f = find_function(module, "f");
    const IrFunction *g = find_function(module, "g");
    assert(f != NULL && g != NULL);
    assert(f->instructions[0].destination == 0);
    assert(g->instructions[0].destination == 0);
    ir_module_free(module);
}
static void test_label_ids_sequential(void){
    IrModule *module = lower_ok("if (true) { 1 } else { 2 }");
    const IrFunction *main_fn = find_function(module, "main");
    int labels[8];
    size_t count = 0;
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        if (main_fn->instructions[i].op == IR_LABEL){
            assert(count < 8);
            labels[count++] = main_fn->instructions[i].label;
        }
    }
    assert(count == 3);
    assert(labels[0] == 0 && labels[1] == 1 && labels[2] == 2);
    ir_module_free(module);
}
static void test_call_lowering_names(void){
    IrModule *module = lower_ok("sqrt(4) + sin(0)");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_CALL) == 2);
    char *text = printed(module);
    assert(strstr(text, "call sqrt(") != NULL);
    assert(strstr(text, "call sin(") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_unknown_expression_kind(void){
    Expr *expr = expr_number("1", 1);
    assert(expr != NULL);
    expr->kind = (ExprKind)99;
    Stmt *stmt = stmt_expression(expr);
    assert(stmt != NULL);
    IrModule *module = (IrModule *)1;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_UNSUPPORTED);
    assert(module == NULL);
    expr->kind = EXPR_NUMBER;
    stmt_free(stmt);
}
static void test_null_symbol_name(void){
    Expr *expr = expr_symbol("x", 1);
    assert(expr != NULL);
    Stmt *stmt = stmt_expression(expr);
    assert(stmt != NULL);
    char *saved = expr->as.symbol.name;
    expr->as.symbol.name = NULL;
    IrModule *module = (IrModule *)1;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_INVALID_AST);
    assert(module == NULL);
    expr->as.symbol.name = saved;
    stmt_free(stmt);
}
static void test_shadowing_stores(void){
    IrModule *module = lower_ok("{ let x = 1; { let x = 2; x } }");
    char *text = printed(module);
    size_t stores = 0;
    const char *p = text;
    while ((p = strstr(p, "declare x")) != NULL){
        stores++;
        p += 9;
    }
    assert(stores == 2);
    free(text);
    ir_module_free(module);
}
static void test_while_if_combined(void){
    IrModule *module = lower_ok("{ let i = 0; while (i < 3) { if (i == 1) { i = 9 } i = i + 1 } }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_BRANCH) == 2);
    assert(count_op(main_fn, IR_LABEL) == 6);
    ir_module_free(module);
}
static void test_closure_capture_lowered_with_capture(void){
    IrModule *module = lower_ok("{ let base = 100; fn addbase(x) { return x + base } addbase(1) }");
    const IrFunction *fn = find_function(module, "addbase");
    assert(fn != NULL);
    assert(fn->capture_count == 1);
    assert(fn->captures[0].function_id == 0);
    assert(fn->captures[0].variable_id == 0);
    ir_module_free(module);
}
static void test_argument_evaluation_order(void){
    IrModule *module = lower_ok("{ let a = 1; let b = 2; pow(a + b, a * b) }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_CALL) == 1);
    const IrInstruction *call = NULL;
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        if (main_fn->instructions[i].op == IR_CALL)
            call = &main_fn->instructions[i];
    }
    assert(call != NULL && call->argument_count == 2);
    assert(call->arguments[0] < call->arguments[1]);
    ir_module_free(module);
}
static void test_constant_values(void){
    IrModule *module = lower_ok("{ let a = 2.5; let b = -3; a }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn->instructions[2].op == IR_CONST);
    assert(main_fn->instructions[2].constant_value == 2.5);
    char *text = printed(module);
    assert(strstr(text, "const 2.5") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_repeated_lower_and_free(void){
    Stmt *stmt = parse_stmt("fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) }");
    for (int i = 0; i < 100; i++){
        IrModule *module = NULL;
        assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
        ir_module_free(module);
    }
    stmt_free(stmt);
}
static void test_semantic_pipeline_before_lowering(void){
    Stmt *stmt = parse_stmt("{ let x = 1; x + missing }");
    assert(semantic_analyze(stmt) == SEMANTIC_UNDEFINED_VARIABLE);
    stmt_free(stmt);
    stmt = parse_stmt("{ let x = 1; x + 1 }");
    assert(semantic_analyze(stmt) == SEMANTIC_OK);
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    ir_module_free(module);
    stmt_free(stmt);
}
static void test_temporary_ids_increase(void){
    IrModule *module = lower_ok("{ let x = 1; ((x + 2) * (3 - x)) / 4 }");
    const IrFunction *main_fn = find_function(module, "main");
    int previous = -1;
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        int d = main_fn->instructions[i].destination;
        if (d > 0){
            assert(d > previous);
            previous = d;
        }
    }
    ir_module_free(module);
}
static void test_return_inside_while_lowering(void){
    IrModule *module = lower_ok("fn f() { while (true) { return 3 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_RETURN) >= 2);
    assert(count_op(fn, IR_JUMP) >= 2);
    ir_module_free(module);
}
static void test_multiline_factorial_module(void){
    IrModule *module = lower_ok("{\nfn fact(n) {\nlet r = 1\nlet i = 1\nwhile (i <= n) {\nr = r * i\ni = i + 1\n}\nreturn r\n}\nfact(5)\n}");
    assert(module->function_count == 2);
    assert(strcmp(module->functions[0].name, "main") == 0);
    assert(strcmp(module->functions[1].name, "fact") == 0);
    ir_module_free(module);
}
static void test_print_null_safe(void){
    ir_print(stdout, NULL);
    ir_print(NULL, NULL);
}
static void test_power_forms(void){
    IrModule *module = lower_ok("{ let a = 2 ^ 3; let b = pow(2, 3); a }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_BINARY) == 1);
    assert(count_op(main_fn, IR_CALL) == 1);
    char *text = printed(module);
    assert(strstr(text, "^") != NULL);
    assert(strstr(text, "call pow(") != NULL);
    free(text);
    ir_module_free(module);
}
static int find_op_from(const IrFunction *function, IrOp op, size_t start){
    for (size_t i = start; i < function->instruction_count; i++){
        if (function->instructions[i].op == op)
            return (int)i;
    }
    return -1;
}
static size_t count_result_writes(const IrFunction *function){
    size_t count = 0;
    for (size_t i = 0; i < function->instruction_count; i++){
        const IrInstruction *instruction = &function->instructions[i];
        if (instruction->destination == 0 && (instruction->op == IR_CONST || instruction->op == IR_MOV))
            count++;
    }
    return count;
}
static int last_return_source(const IrFunction *function){
    for (size_t i = function->instruction_count; i > 0; i--){
        if (function->instructions[i - 1].op == IR_RETURN)
            return function->instructions[i - 1].source1;
    }
    return -1;
}
static void test_if_without_else_final_in_function(void){
    IrModule *module = lower_ok("fn f() { if (true) { 42 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(last_return_source(fn) == 0);
    int branch = find_op_from(fn, IR_BRANCH, 0);
    assert(branch >= 0);
    int jump = find_op_from(fn, IR_JUMP, (size_t)branch);
    assert(jump > branch);
    int end_jump = find_op_from(fn, IR_JUMP, (size_t)jump + 1);
    assert(end_jump > jump);
    int false_label = find_op_from(fn, IR_LABEL, (size_t)end_jump);
    assert(false_label > jump);
    const IrInstruction *zero = &fn->instructions[false_label + 1];
    assert(zero->op == IR_CONST);
    assert(zero->destination == 0);
    assert(zero->constant_value == 0.0);
    ir_module_free(module);
}
static void test_if_else_final_result(void){
    IrModule *module = lower_ok("fn f() { if (true) { 10 } else { 20 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_MOV) == 2);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_nested_if_final_result(void){
    IrModule *module = lower_ok("fn f(x) { if (x > 10) { if (x > 20) { 3 } else { 2 } } else { 1 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_BRANCH) == 2);
    assert(count_op(fn, IR_MOV) == 3);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_while_zero_result(void){
    IrModule *module = lower_ok("fn f() { while (false) { 42 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(last_return_source(fn) == 0);
    int cond_label = find_op_from(fn, IR_LABEL, 0);
    assert(cond_label > 0);
    const IrInstruction *before = &fn->instructions[cond_label - 1];
    assert(before->op == IR_CONST && before->destination == 0 && before->constant_value == 0.0);
    ir_module_free(module);
}
static void test_while_multiple_result(void){
    IrModule *module = lower_ok("fn f() { let i = 0; while (i < 3) { i = i + 1; i * 10 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_MOV) >= 2);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_empty_blocks_result(void){
    IrModule *module = lower_ok("fn f() { {} }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_result_writes(fn) >= 3);
    assert(last_return_source(fn) == 0);
    assert(count_op(fn, IR_MOV) == 0);
    ir_module_free(module);
}
static void test_function_final_while(void){
    IrModule *module = lower_ok("fn f() { let i = 0; while (i < 2) { i = i + 1 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_LABEL) == 3);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_explicit_return_source(void){
    IrModule *module = lower_ok("fn f() { return 42 }");
    const IrFunction *fn = find_function(module, "f");
    int first_return = find_op_from(fn, IR_RETURN, 0);
    assert(first_return >= 0);
    assert(fn->instructions[first_return].source1 != 0);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_nested_block_result_propagation(void){
    IrModule *module = lower_ok("fn f() { { { 42 } } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_MOV) == 1);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_main_final_if_without_else(void){
    IrModule *module = lower_ok("if (false) { 42 }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(last_return_source(main_fn) == 0);
    assert(count_result_writes(main_fn) >= 2);
    ir_module_free(module);
}
static void test_main_final_while_zero(void){
    IrModule *module = lower_ok("while (false) { 42 }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(last_return_source(main_fn) == 0);
    int cond_label = find_op_from(main_fn, IR_LABEL, 0);
    assert(cond_label > 0);
    assert(main_fn->instructions[cond_label - 1].op == IR_CONST);
    assert(main_fn->instructions[cond_label - 1].destination == 0);
    ir_module_free(module);
}
static void test_assignment_final_result(void){
    IrModule *module = lower_ok("fn f() { let x = 1; x = 42 }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    int last_mov = -1;
    for (size_t i = 0; i < fn->instruction_count; i++){
        if (fn->instructions[i].op == IR_MOV)
            last_mov = (int)i;
    }
    assert(last_mov > 0);
    assert(fn->instructions[last_mov].destination == 0);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_let_final_no_result_update(void){
    IrModule *module = lower_ok("fn f() { let x = 42 }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_MOV) == 0);
    assert(count_op(fn, IR_DECLARE) == 1);
    assert(count_op(fn, IR_STORE) == 0);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_function_decl_no_result_update(void){
    IrModule *module = lower_ok("{ 7; fn g() { return 1 } }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(main_fn != NULL);
    assert(count_op(main_fn, IR_MOV) == 1);
    assert(last_return_source(main_fn) == 0);
    ir_module_free(module);
}
static void test_if_false_overwrites_previous_result(void){
    IrModule *module = lower_ok("fn f() { 7; if (false) { 9 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    int mov = find_op_from(fn, IR_MOV, 0);
    assert(mov >= 0);
    bool zero_after = false;
    for (size_t i = (size_t)mov + 1; i < fn->instruction_count; i++){
        const IrInstruction *instruction = &fn->instructions[i];
        if (instruction->op == IR_CONST && instruction->destination == 0 && instruction->constant_value == 0.0)
            zero_after = true;
    }
    assert(zero_after);
    ir_module_free(module);
}
static void test_while_zero_overwrites_previous_result(void){
    IrModule *module = lower_ok("fn f() { 7; while (false) { 9 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    int mov = find_op_from(fn, IR_MOV, 0);
    assert(mov >= 0);
    int cond_label = find_op_from(fn, IR_LABEL, (size_t)mov);
    assert(cond_label > mov);
    assert(fn->instructions[cond_label - 1].op == IR_CONST);
    assert(fn->instructions[cond_label - 1].destination == 0);
    ir_module_free(module);
}
static void test_else_if_final_result(void){
    IrModule *module = lower_ok("fn f(x) { if (x > 2) { 3 } else if (x > 1) { 2 } else { 1 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_BRANCH) == 2);
    assert(count_op(fn, IR_MOV) == 3);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_if_branch_ending_with_let(void){
    IrModule *module = lower_ok("fn f() { if (true) { let x = 5 } else { 2 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_MOV) == 1);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_while_body_ending_with_let(void){
    IrModule *module = lower_ok("fn f() { let i = 0; while (i < 1) { let t = 5; i = t } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_MOV) >= 1);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_explicit_return_in_if_source(void){
    IrModule *module = lower_ok("fn f(x) { if (x) { return 42 } return 0 }");
    const IrFunction *fn = find_function(module, "f");
    int first_return = find_op_from(fn, IR_RETURN, 0);
    assert(first_return > 0);
    assert(fn->instructions[first_return].source1 != 0);
    ir_module_free(module);
}
static void test_explicit_return_in_while_source(void){
    IrModule *module = lower_ok("fn f() { while (true) { return 7 } }");
    const IrFunction *fn = find_function(module, "f");
    int first_return = find_op_from(fn, IR_RETURN, 0);
    assert(first_return > 0);
    assert(fn->instructions[first_return].source1 != 0);
    ir_module_free(module);
}
static void test_result_slot_initialized_first(void){
    IrModule *module = lower_ok("{ fn f() { return 1 } fn g(x) = x }");
    for (size_t i = 0; i < module->function_count; i++){
        const IrFunction *fn = &module->functions[i];
        assert(fn->instruction_count > 0);
        assert(fn->instructions[0].op == IR_CONST);
        assert(fn->instructions[0].destination == 0);
        assert(fn->instructions[0].constant_value == 0.0);
    }
    ir_module_free(module);
}
static void test_all_mov_target_result_slot(void){
    IrModule *module = lower_ok("{ let x = 1; x = 2; if (x) { x } else { x = 3 } }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_MOV) >= 2);
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        if (main_fn->instructions[i].op == IR_MOV)
            assert(main_fn->instructions[i].destination == 0);
    }
    ir_module_free(module);
}
static void test_deterministic_control_flow_lowering(void){
    Stmt *stmt = parse_stmt("fn f(n) { let i = 0; while (i < n) { if (i == 2) { return i } i = i + 1 } return 0 }");
    IrModule *a = NULL;
    IrModule *b = NULL;
    assert(ir_lower_statement(stmt, &a) == IR_LOWER_OK);
    assert(ir_lower_statement(stmt, &b) == IR_LOWER_OK);
    char *ta = printed(a);
    char *tb = printed(b);
    assert(strcmp(ta, tb) == 0);
    free(ta);
    free(tb);
    ir_module_free(a);
    ir_module_free(b);
    stmt_free(stmt);
}
static void test_control_program_ast_unchanged(void){
    Stmt *stmt = parse_stmt("{ let i = 0; let total = 0; while (i <= 4) { if (i == 2) { total = total + 10 } else { total = total + i } i = i + 1 } total }");
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    Environment env;
    double result = 0;
    environment_init(&env);
    assert(eval_statement(stmt, &env, &result) == EVAL_OK && result == 18);
    environment_free(&env);
    ir_module_free(module);
    stmt_free(stmt);
}
static void test_partial_failure_in_while_body(void){
    Stmt **body_stmts = calloc(1, sizeof(*body_stmts));
    assert(body_stmts != NULL);
    body_stmts[0] = stmt_expression(expr_number("bad", 3));
    assert(body_stmts[0] != NULL);
    Stmt *stmt = stmt_while(expr_number("1", 1), stmt_block(body_stmts, 1));
    assert(stmt != NULL);
    IrModule *module = (IrModule *)1;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_INVALID_AST);
    assert(module == NULL);
    stmt_free(stmt);
}
static void test_deep_block_result_resets(void){
    IrModule *module = lower_ok("fn f() { {{{{{ 42 }}}}}}");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_result_writes(fn) >= 6);
    assert(count_op(fn, IR_MOV) == 1);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_deep_nested_if_results(void){
    char source[2048];
    strcpy(source, "fn f() { ");
    for (int i = 0; i < 20; i++)
        strcat(source, "if (true) { ");
    strcat(source, "42");
    for (int i = 0; i < 20; i++)
        strcat(source, " }");
    strcat(source, " }");
    IrModule *module = lower_ok(source);
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_BRANCH) == 20);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_assign_in_loop_writes_result(void){
    IrModule *module = lower_ok("fn f() { let i = 0; while (i < 2) { i = i + 1 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_STORE) == 1);
    assert(count_op(fn, IR_DECLARE) == 1);
    assert(count_op(fn, IR_MOV) >= 1);
    ir_module_free(module);
}
static void test_empty_nested_block_resets_result(void){
    IrModule *module = lower_ok("fn f() { 5; {} }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    int mov = find_op_from(fn, IR_MOV, 0);
    assert(mov >= 0);
    bool reset_after = false;
    for (size_t i = (size_t)mov + 1; i < fn->instruction_count; i++){
        const IrInstruction *instruction = &fn->instructions[i];
        if (instruction->op == IR_CONST && instruction->destination == 0)
            reset_after = true;
    }
    assert(reset_after);
    ir_module_free(module);
}
static void test_if_else_assign_branches(void){
    IrModule *module = lower_ok("fn f(c) { let x = 0; if (c) { x = 1 } else { x = 2 } }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_STORE) == 2);
    assert(count_op(fn, IR_DECLARE) == 1);
    assert(count_op(fn, IR_MOV) == 2);
    ir_module_free(module);
}
static void test_while_body_label_resets_result(void){
    IrModule *module = lower_ok("fn f() { let i = 0; while (i < 2) { i = i + 1 } }");
    const IrFunction *fn = find_function(module, "f");
    int body_label = -1;
    int seen_labels = 0;
    for (size_t i = 0; i < fn->instruction_count; i++){
        if (fn->instructions[i].op == IR_LABEL){
            seen_labels++;
            if (seen_labels == 2)
                body_label = (int)i;
        }
    }
    assert(body_label > 0);
    const IrInstruction *reset = &fn->instructions[body_label + 1];
    assert(reset->op == IR_CONST && reset->destination == 0);
    ir_module_free(module);
}
static void test_main_single_expression_result(void){
    IrModule *module = lower_ok("42");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_MOV) == 1);
    assert(last_return_source(main_fn) == 0);
    ir_module_free(module);
}
static void test_main_single_let_result(void){
    IrModule *module = lower_ok("let x = 42");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_MOV) == 0);
    assert(count_op(main_fn, IR_DECLARE) == 1);
    assert(last_return_source(main_fn) == 0);
    ir_module_free(module);
}
static void test_expression_bodied_result_slot(void){
    IrModule *module = lower_ok("fn f(x) = x + 1");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_MOV) == 1);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_bare_return_source(void){
    IrModule *module = lower_ok("fn f() { return }");
    const IrFunction *fn = find_function(module, "f");
    int first_return = find_op_from(fn, IR_RETURN, 0);
    assert(first_return > 0);
    assert(fn->instructions[first_return].source1 != 0);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_logical_expression_result(void){
    IrModule *module = lower_ok("fn f(a, b) { a && b }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_BRANCH) == 1);
    assert(count_op(fn, IR_MOV) == 1);
    ir_module_free(module);
}
static void test_call_expression_result(void){
    IrModule *module = lower_ok("fn f() { sqrt(9) }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_CALL) == 1);
    assert(count_op(fn, IR_MOV) == 1);
    ir_module_free(module);
}
static void test_null_while_body(void){
    Stmt *stmt = stmt_while(expr_number("1", 1), NULL);
    assert(stmt != NULL);
    IrModule *module = (IrModule *)1;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_INVALID_AST);
    assert(module == NULL);
    stmt_free(stmt);
}
static void test_null_then_branch(void){
    Stmt *stmt = stmt_if(expr_number("1", 1), NULL, NULL);
    assert(stmt != NULL);
    IrModule *module = (IrModule *)1;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_INVALID_AST);
    assert(module == NULL);
    stmt_free(stmt);
}
static void test_comparison_expression_result(void){
    IrModule *module = lower_ok("fn f(x) { !x > 1 }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_MOV) == 1);
    assert(count_op(fn, IR_UNARY) == 1);
    ir_module_free(module);
}
static void test_nested_control_flow_structure(void){
    IrModule *module = lower_ok("fn f(n) { let i = 0; while (i < n) { if (i == 3) { return i } i = i + 1 } return 0 }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(count_op(fn, IR_BRANCH) == 2);
    assert(count_op(fn, IR_LABEL) == 6);
    assert(last_return_source(fn) == 0);
    ir_module_free(module);
}
static void test_variable_ids_deterministic(void){
    IrModule *a = lower_ok("{ let x = 1; { let x = 2; x } }");
    IrModule *b = lower_ok("{ let x = 1; { let x = 2; x } }");
    char *ta = printed(a);
    char *tb = printed(b);
    assert(strcmp(ta, tb) == 0);
    assert(strstr(ta, "declare x#0") != NULL);
    assert(strstr(ta, "declare x#1") != NULL);
    free(ta);
    free(tb);
    ir_module_free(a);
    ir_module_free(b);
}
static void test_shadow_load_ids(void){
    IrModule *module = lower_ok("{ let x = 1; { let x = 2; x }; x }");
    char *text = printed(module);
    assert(strstr(text, "load x#0") != NULL);
    assert(strstr(text, "load x#1") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_assignment_resolves_nearest_id(void){
    IrModule *module = lower_ok("{ let x = 1; { x = 5 } }");
    char *text = printed(module);
    assert(strstr(text, "store x#0") != NULL);
    free(text);
    ir_module_free(module);
    module = lower_ok("{ let x = 1; { let x = 2; x = 5 } }");
    text = printed(module);
    assert(strstr(text, "store x#1") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_parameter_variable_ids(void){
    IrModule *module = lower_ok("fn f(a, b) { let c = a + b; return c }");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    assert(fn->parameter_count == 2);
    assert(fn->parameter_ids != NULL);
    assert(fn->parameter_ids[0] == 0 && fn->parameter_ids[1] == 1);
    char *text = printed(module);
    assert(strstr(text, "declare c#2") != NULL);
    assert(strstr(text, "load a#0") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_relet_same_scope_uses_store(void){
    IrModule *module = lower_ok("{ let x = 1; let x = 2; x }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_DECLARE) == 1);
    assert(count_op(main_fn, IR_STORE) == 1);
    ir_module_free(module);
}
static void test_loop_body_variable_id(void){
    IrModule *module = lower_ok("{ let i = 0; while (i < 1) { let t = 5; i = t } }");
    const IrFunction *main_fn = find_function(module, "main");
    assert(count_op(main_fn, IR_DECLARE) == 2);
    char *text = printed(module);
    assert(strstr(text, "declare t#1") != NULL);
    assert(strstr(text, "load t#1") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_nested_function_variable_ids_restart(void){
    IrModule *module = lower_ok("fn outer(a) { let b = a; fn inner(c) { return c } return inner(b) }");
    const IrFunction *outer = find_function(module, "outer");
    const IrFunction *inner = find_function(module, "inner");
    assert(outer != NULL && inner != NULL);
    assert(outer->parameter_ids[0] == 0);
    assert(inner->parameter_ids[0] == 0);
    char *text = printed(module);
    assert(strstr(text, "declare b#1") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_loop_assignment_ids(void){
    IrModule *module = lower_ok("{ let i = 0; while (i < 1) { let t = 5; t = t + 1; i = t } }");
    char *text = printed(module);
    assert(strstr(text, "declare t#1") != NULL);
    assert(strstr(text, "store t#1") != NULL);
    assert(strstr(text, "store i#0") != NULL);
    free(text);
    ir_module_free(module);
}
static void test_function_ids_deterministic(void){
    IrModule *a = lower_ok("{ fn value() = 1; { fn value() = 2; value() } }");
    IrModule *b = lower_ok("{ fn value() = 1; { fn value() = 2; value() } }");
    char *ta = printed(a);
    char *tb = printed(b);
    assert(strcmp(ta, tb) == 0);
    assert(strstr(ta, "function value#1") != NULL);
    assert(strstr(ta, "function value#2") != NULL);
    free(ta);
    free(tb);
    ir_module_free(a);
    ir_module_free(b);
}
static void test_call_target_ids_sequence(void){
    IrModule *module = lower_ok("{ fn value() = 1; let a = value(); { fn value() = 2; let b = value() } value() }");
    const IrFunction *main_fn = find_function(module, "main");
    int ids[8];
    size_t count = 0;
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        if (main_fn->instructions[i].op == IR_CALL){
            assert(count < 8);
            ids[count++] = main_fn->instructions[i].function_id;
        }
    }
    assert(count == 3);
    assert(ids[0] == 1 && ids[1] == 2 && ids[2] == 1);
    ir_module_free(module);
}
static void test_forward_call_resolves_predeclared(void){
    IrModule *module = lower_ok("{ let r = f(); fn f() { return 7 } }");
    const IrFunction *main_fn = find_function(module, "main");
    const IrFunction *fn = find_function(module, "f");
    assert(fn != NULL);
    int found = 0;
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        if (main_fn->instructions[i].op == IR_CALL && main_fn->instructions[i].function_id == fn->id)
            found = 1;
    }
    assert(found);
    ir_module_free(module);
}
static void test_undefined_call_lowering_fails(void){
    Stmt *stmt = parse_stmt("{ fn f() { return missing() } }");
    IrModule *module = (IrModule *)1;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_INVALID_AST);
    assert(module == NULL);
    stmt_free(stmt);
}
static void test_recursive_call_id_matches_self(void){
    IrModule *module = lower_ok("fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) }");
    const IrFunction *fn = find_function(module, "fact");
    assert(fn != NULL);
    int found = 0;
    for (size_t i = 0; i < fn->instruction_count; i++){
        if (fn->instructions[i].op == IR_CALL && fn->instructions[i].function_id == fn->id)
            found = 1;
    }
    assert(found);
    ir_module_free(module);
}
static void test_mutual_call_ids(void){
    IrModule *module = lower_ok("{ fn even(n) { if (n == 0) { return true } return odd(n - 1) } fn odd(n) { if (n == 0) { return false } return even(n - 1) } }");
    const IrFunction *even_fn = find_function(module, "even");
    const IrFunction *odd_fn = find_function(module, "odd");
    assert(even_fn != NULL && odd_fn != NULL);
    assert(even_fn->id != odd_fn->id);
    int even_calls_odd = 0;
    int odd_calls_even = 0;
    for (size_t i = 0; i < even_fn->instruction_count; i++){
        if (even_fn->instructions[i].op == IR_CALL && even_fn->instructions[i].function_id == odd_fn->id)
            even_calls_odd = 1;
    }
    for (size_t i = 0; i < odd_fn->instruction_count; i++){
        if (odd_fn->instructions[i].op == IR_CALL && odd_fn->instructions[i].function_id == even_fn->id)
            odd_calls_even = 1;
    }
    assert(even_calls_odd && odd_calls_even);
    ir_module_free(module);
}
static void test_builtin_call_id_minus_one(void){
    IrModule *module = lower_ok("{ fn sin(x) { return 99 } sin(0) }");
    const IrFunction *main_fn = find_function(module, "main");
    int found = 0;
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        if (main_fn->instructions[i].op == IR_CALL && main_fn->instructions[i].function_id == -1)
            found = 1;
    }
    assert(found);
    ir_module_free(module);
}
static void test_function_id_allocation_order(void){
    IrModule *module = lower_ok("{ fn a() { fn inner() { return 1 } return inner() } fn b() { return 2 } }");
    assert(module->function_count == 4);
    assert(strcmp(module->functions[0].name, "main") == 0 && module->functions[0].id == 0);
    assert(strcmp(module->functions[1].name, "a") == 0 && module->functions[1].id == 1);
    assert(strcmp(module->functions[2].name, "b") == 0 && module->functions[2].id == 2);
    assert(strcmp(module->functions[3].name, "inner") == 0 && module->functions[3].id == 3);
    ir_module_free(module);
}
static void test_redefinition_predeclared_ids(void){
    IrModule *module = lower_ok("{ fn f() = 1; let a = f(); fn f() = 2; f() }");
    const IrFunction *main_fn = find_function(module, "main");
    int ids[4];
    size_t count = 0;
    for (size_t i = 0; i < main_fn->instruction_count; i++){
        if (main_fn->instructions[i].op == IR_CALL){
            assert(count < 4);
            ids[count++] = main_fn->instructions[i].function_id;
        }
    }
    assert(count == 2);
    assert(ids[0] == 2 && ids[1] == 2);
    ir_module_free(module);
}
static void test_function_in_loop_id(void){
    IrModule *module = lower_ok("{ let i = 0; while (i < 1) { fn pick() { return 5 } i = pick() } }");
    assert(module->function_count == 2);
    assert(strcmp(module->functions[1].name, "pick") == 0);
    assert(module->functions[1].id == 1);
    ir_module_free(module);
}
static void test_nested_call_resolves_outer_id(void){
    IrModule *module = lower_ok("{ fn helper() { return 1 } fn outer() { fn inner() { return helper() } return inner() } }");
    const IrFunction *inner = find_function(module, "inner");
    const IrFunction *helper = find_function(module, "helper");
    assert(inner != NULL && helper != NULL);
    int found = 0;
    for (size_t i = 0; i < inner->instruction_count; i++){
        if (inner->instructions[i].op == IR_CALL && inner->instructions[i].function_id == helper->id)
            found = 1;
    }
    assert(found);
    ir_module_free(module);
}
int main(void){
    test_module_construction();
    test_constant_lowering();
    test_arithmetic_lowering();
    test_task_example_program();
    test_comparison_lowering();
    test_unary_lowering();
    test_logical_short_circuit_lowering();
    test_load_store_assign();
    test_if_lowering();
    test_while_lowering();
    test_return_lowering();
    test_function_definitions_and_calls();
    test_recursive_function_lowering();
    test_unique_temporaries();
    test_deterministic_repeated_lowering();
    test_invalid_ast_lowering();
    test_partial_lowering_failure();
    test_ast_not_modified_by_lowering();
    test_empty_block_and_function();
    test_nested_function_lowering();
    test_expression_bodied_function();
    test_printer_format();
    test_status_strings();
    test_manual_ir_construction();
    test_temps_restart_per_function();
    test_label_ids_sequential();
    test_call_lowering_names();
    test_unknown_expression_kind();
    test_null_symbol_name();
    test_shadowing_stores();
    test_while_if_combined();
    test_closure_capture_lowered_with_capture();
    test_argument_evaluation_order();
    test_constant_values();
    test_repeated_lower_and_free();
    test_semantic_pipeline_before_lowering();
    test_temporary_ids_increase();
    test_return_inside_while_lowering();
    test_multiline_factorial_module();
    test_print_null_safe();
    test_power_forms();
    test_if_without_else_final_in_function();
    test_if_else_final_result();
    test_nested_if_final_result();
    test_while_zero_result();
    test_while_multiple_result();
    test_empty_blocks_result();
    test_function_final_while();
    test_explicit_return_source();
    test_nested_block_result_propagation();
    test_main_final_if_without_else();
    test_main_final_while_zero();
    test_assignment_final_result();
    test_let_final_no_result_update();
    test_function_decl_no_result_update();
    test_if_false_overwrites_previous_result();
    test_while_zero_overwrites_previous_result();
    test_else_if_final_result();
    test_if_branch_ending_with_let();
    test_while_body_ending_with_let();
    test_explicit_return_in_if_source();
    test_explicit_return_in_while_source();
    test_result_slot_initialized_first();
    test_all_mov_target_result_slot();
    test_deterministic_control_flow_lowering();
    test_control_program_ast_unchanged();
    test_partial_failure_in_while_body();
    test_deep_block_result_resets();
    test_deep_nested_if_results();
    test_assign_in_loop_writes_result();
    test_empty_nested_block_resets_result();
    test_if_else_assign_branches();
    test_while_body_label_resets_result();
    test_main_single_expression_result();
    test_main_single_let_result();
    test_expression_bodied_result_slot();
    test_bare_return_source();
    test_logical_expression_result();
    test_call_expression_result();
    test_null_while_body();
    test_null_then_branch();
    test_comparison_expression_result();
    test_nested_control_flow_structure();
    test_variable_ids_deterministic();
    test_shadow_load_ids();
    test_assignment_resolves_nearest_id();
    test_parameter_variable_ids();
    test_relet_same_scope_uses_store();
    test_loop_body_variable_id();
    test_nested_function_variable_ids_restart();
    test_loop_assignment_ids();
    test_function_ids_deterministic();
    test_call_target_ids_sequence();
    test_forward_call_resolves_predeclared();
    test_undefined_call_lowering_fails();
    test_recursive_call_id_matches_self();
    test_mutual_call_ids();
    test_builtin_call_id_minus_one();
    test_function_id_allocation_order();
    test_redefinition_predeclared_ids();
    test_function_in_loop_id();
    test_nested_call_resolves_outer_id();
    puts("ir tests passed");
    return 0;
}
