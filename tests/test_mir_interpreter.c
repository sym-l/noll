#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "parser.h"
#include "tokenizer.h"
#include "ast.h"
#include "environment.h"
#include "eval.h"
#include "ir.h"
#include "ir_lower.h"
#include "ir_interpreter.h"
#include "mir.h"
#include "mir_lower.h"
#include "mir_interpreter.h"
#include "mir_validate.h"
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
typedef struct {
    EvalStatus ast_status;
    IrInterpreterStatus ir_status;
    MirInterpreterStatus mir_status;
    double ast_result;
    double ir_result;
    double mir_result;
} TripleResult;
static TripleResult run_three(const char *source){
    Stmt *stmt = parse_stmt(source);
    TripleResult out;
    memset(&out, 0, sizeof(out));
    Environment env;
    environment_init(&env);
    out.ast_status = eval_statement(stmt, &env, &out.ast_result);
    environment_free(&env);
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    out.ir_status = ir_interpret(module, &out.ir_result);
    MirModule *mir = NULL;
    assert(mir_lower(module, &mir) == MIR_LOWER_OK);
    out.mir_status = mir_interpret(mir, &out.mir_result);
    mir_module_free(mir);
    ir_module_free(module);
    stmt_free(stmt);
    return out;
}
static void check_three(const char *source, double expected){
    TripleResult result = run_three(source);
    assert(result.ast_status == EVAL_OK);
    assert(result.ir_status == IR_INTERPRETER_OK);
    assert(result.mir_status == MIR_INTERPRETER_OK);
    assert(result.ast_result == expected);
    assert(result.ir_result == expected);
    assert(result.mir_result == expected);
}
static void test_arithmetic(void){
    check_three("42", 42);
    check_three("{ let x = 10; let y = 20; x + y * 2 }", 50);
    check_three("{ 2 + 3 * 4 - 1 }", 13);
    check_three("{ -5 + +3 }", -2);
    check_three("{ 7 / 2 }", 3.5);
    check_three("{ 2 ^ 10 }", 1024);
    check_three("{ let x = 5; -x * 2 }", -10);
}
static void test_variables_shadowing_assignments(void){
    check_three("{ let x = 1; { let x = 2 }; x }", 1);
    check_three("{ let x = 1; { x = 2 }; x }", 2);
    check_three("{ let x = 1; let x = 5; x }", 5);
    check_three("{ let x = 1; x = x + 4; x }", 5);
    check_three("{ let x = 3; { let y = x + 1; { let x = y * 2 }; x } }", 3);
}
static void test_branches_and_loops(void){
    check_three("{ let x = 5; if (x > 3) { x = 1 } else { x = 2 } x }", 1);
    check_three("{ let x = 1; if (x > 3) { x = 1 } else { x = 2 } x }", 2);
    check_three("{ let x = 2; if (x == 1) { x = 10 } else if (x == 2) { x = 20 } else { x = 30 } x }", 20);
    check_three("{ let i = 0; let acc = 0; while (i < 5) { acc = acc + i; i = i + 1 } acc }", 10);
    check_three("{ let i = 0; while (i < 3) { i = i + 1 } i }", 3);
    check_three("{ let x = 1 < 2 == true; let y = !false && true || false; x + y }", 2);
}
static void test_functions_recursion_builtins(void){
    check_three("{ fn add(a, b) { return a + b } add(19, 23) }", 42);
    check_three("{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(6) }", 720);
    check_three("{ fn fib(n) { if (n < 2) { return n } return fib(n - 1) + fib(n - 2) } fib(10) }", 55);
    check_three("{ fn f(x) { return x * 2 } f(3) + f(4) + f(5) }", 24);
    check_three("{ fn even(n) { if (n == 0) { return 1 } return odd(n - 1) } fn odd(n) { if (n == 0) { return 0 } return even(n - 1) } even(10) }", 1);
    check_three("{ pow(2, 10) }", 1024);
    check_three("{ sqrt(49) + floor(2.7) }", 9);
    check_three("{ abs(0 - 5) + sin(0) + cos(0) }", 6);
}
static void test_nested_captures(void){
    check_three("{ let c = 0; fn inc() { c = c + 1; return c } inc() + inc() + inc() }", 6);
    check_three("{ let x = 10; fn getx() { return x } fn addx(y) { return x + y } getx() + addx(1) }", 21);
    check_three("{ fn outer(a) { fn inner(b) { return a + b } return inner(1) } outer(41) }", 42);
    check_three("{ let total = 0; fn add_to(n) { total = total + n; return total } add_to(10) + add_to(1) }", 21);
    check_three("{ fn make() { let n = 100; fn read() { return n } return read() } make() }", 100);
}
static void test_multiple_calls_independent(void){
    check_three("{ fn counter(start) { let c = start; fn inc() { c = c + 1; return c } inc() } counter(40) + counter(1) }", 43);
    check_three("{ fn f(x) { if (x > 0) { return f(x - 1) + 1 } return 0 } f(50) }", 50);
}
static void check_error(const char *source, EvalStatus ast_expected, IrInterpreterStatus ir_expected, MirInterpreterStatus mir_expected){
    TripleResult result = run_three(source);
    assert(result.ast_status == ast_expected);
    assert(result.ir_status == ir_expected);
    assert(result.mir_status == mir_expected);
}
static void test_runtime_errors_and_limits(void){
    check_error("{ 1 / 0 }", EVAL_DIVISION_BY_ZERO, IR_INTERPRETER_RUNTIME_ERROR, MIR_INTERPRETER_RUNTIME_ERROR);
    check_error("{ sqrt(0 - 1) }", EVAL_MATH_ERROR, IR_INTERPRETER_RUNTIME_ERROR, MIR_INTERPRETER_RUNTIME_ERROR);
    check_error("{ pow(10, 400) }", EVAL_MATH_ERROR, IR_INTERPRETER_RUNTIME_ERROR, MIR_INTERPRETER_RUNTIME_ERROR);
    check_error("{ while (true) { } }", EVAL_LOOP_LIMIT, IR_INTERPRETER_LOOP_LIMIT, MIR_INTERPRETER_LOOP_LIMIT);
    check_error("{ fn f(n) { return f(n + 1) } f(0) }", EVAL_RECURSION_LIMIT, IR_INTERPRETER_RECURSION_LIMIT, MIR_INTERPRETER_RECURSION_LIMIT);
    double value = 0.0;
    assert(mir_interpret(NULL, &value) == MIR_INTERPRETER_INVALID_MODULE);
    assert(mir_interpret(NULL, NULL) == MIR_INTERPRETER_INVALID_MODULE);
    Stmt *stmt = parse_stmt("{ 1 / 0 }");
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    stmt_free(stmt);
    MirModule *mir = NULL;
    assert(mir_lower(module, &mir) == MIR_LOWER_OK);
    MirInterpreterDiagnostic diag;
    assert(mir_interpret_diag(mir, &value, &diag) == MIR_INTERPRETER_RUNTIME_ERROR);
    assert(diag.status == MIR_INTERPRETER_RUNTIME_ERROR);
    assert(diag.function_index == 0);
    assert(diag.line >= 1);
    mir_module_free(mir);
    ir_module_free(module);
    assert(strcmp(mir_interpreter_status_string(MIR_INTERPRETER_LOOP_LIMIT), "loop limit exceeded") == 0);
    assert(mir_interpreter_status_string((MirInterpreterStatus)999) != NULL);
}
static char *test_strdup(const char *text){
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    assert(copy != NULL);
    memcpy(copy, text, length + 1);
    return copy;
}
static MirModule *make_hand_module(int mismatch_store){
    MirModule *module = calloc(1, sizeof(*module));
    assert(module != NULL);
    module->functions = calloc(1, sizeof(*module->functions));
    assert(module->functions != NULL);
    module->function_count = 1;
    MirFunction *function = &module->functions[0];
    function->id = 0;
    function->lexical_parent_id = -1;
    function->name = test_strdup("main");
    function->return_kind = mismatch_store ? MIR_VALUE_FLOAT : MIR_VALUE_INT;
    function->blocks = calloc(1, sizeof(*function->blocks));
    assert(function->blocks != NULL);
    function->block_count = 1;
    MirBasicBlock *block = &function->blocks[0];
    block->id = 0;
    block->reachable = 1;
    block->has_return = 1;
    size_t count = mismatch_store ? 4 : 5;
    block->instructions = calloc(count, sizeof(*block->instructions));
    assert(block->instructions != NULL);
    block->instruction_count = count;
    block->end_index = count;
    for (size_t i = 0; i < count; i++){
        block->instructions[i].destination = -1;
        block->instructions[i].source1 = -1;
        block->instructions[i].source2 = -1;
        block->instructions[i].slot_id = -1;
        block->instructions[i].label_id = -1;
        block->instructions[i].function_id = -1;
        block->instructions[i].kind = MIR_VALUE_FLOAT;
        block->instructions[i].line = 1;
        block->instructions[i].column = 1;
    }
    if (mismatch_store){
        function->slots = calloc(1, sizeof(*function->slots));
        assert(function->slots != NULL);
        function->slot_count = 1;
        function->slots[0].slot_id = 0;
        function->slots[0].variable_id = 0;
        function->slots[0].name = test_strdup("x");
        function->slots[0].kind = MIR_VALUE_FLOAT;
        block->instructions[0].op = MIR_CONST_INT;
        block->instructions[0].destination = 0;
        block->instructions[0].int_value = 7;
        block->instructions[1].op = MIR_STORE;
        block->instructions[1].slot_id = 0;
        block->instructions[1].source1 = 0;
        block->instructions[2].op = MIR_LOAD;
        block->instructions[2].destination = 1;
        block->instructions[2].slot_id = 0;
        block->instructions[3].op = MIR_RETURN;
        block->instructions[3].source1 = 1;
        return module;
    }
    block->instructions[0].op = MIR_CONST_FLOAT;
    block->instructions[0].destination = 0;
    block->instructions[0].float_value = 3.7;
    block->instructions[1].op = MIR_FTOI;
    block->instructions[1].destination = 1;
    block->instructions[1].source1 = 0;
    block->instructions[2].op = MIR_CONST_INT;
    block->instructions[2].destination = 2;
    block->instructions[2].int_value = 1;
    block->instructions[3].op = MIR_ADD;
    block->instructions[3].destination = 3;
    block->instructions[3].source1 = 1;
    block->instructions[3].source2 = 2;
    block->instructions[3].kind = MIR_VALUE_INT;
    block->instructions[4].op = MIR_RETURN;
    block->instructions[4].source1 = 3;
    return module;
}
static void test_handwritten_int_operations(void){
    MirModule *mir = make_hand_module(0);
    assert(mir_validate(mir) == MIR_VALID_OK);
    double value = 0.0;
    assert(mir_interpret(mir, &value) == MIR_INTERPRETER_OK);
    assert(value == 4.0);
    mir_module_free(mir);
    mir = make_hand_module(1);
    assert(mir_validate(mir) == MIR_VALID_OK);
    assert(mir_interpret(mir, &value) == MIR_INTERPRETER_RUNTIME_ERROR);
    mir_module_free(mir);
}
static void test_invalid_mir_rejected_before_execution(void){
    Stmt *stmt = parse_stmt("{ let x = 1; x + 1 }");
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    stmt_free(stmt);
    MirModule *mir = NULL;
    assert(mir_lower(module, &mir) == MIR_LOWER_OK);
    int mutated = 0;
    for (size_t b = 0; b < mir->functions[0].block_count && !mutated; b++){
        for (size_t i = 0; i < mir->functions[0].blocks[b].instruction_count && !mutated; i++){
            if (mir->functions[0].blocks[b].instructions[i].op == MIR_LOAD){
                mir->functions[0].blocks[b].instructions[i].slot_id = 9999;
                mutated = 1;
            }
        }
    }
    assert(mutated);
    double value = 0.0;
    assert(mir_interpret(mir, &value) == MIR_INTERPRETER_INVALID_MIR);
    mir_module_free(mir);
    ir_module_free(module);
}
typedef struct {
    uint32_t state;
} Rng;
static uint32_t rng_next(Rng *rng){
    rng->state = rng->state * 1664525u + 1013904223u;
    return rng->state >> 16;
}
static uint32_t rng_below(Rng *rng, uint32_t limit){
    return limit ? rng_next(rng) % limit : 0;
}
typedef struct {
    char *text;
    size_t length;
    size_t capacity;
} StrBuf;
static void sb_puts(StrBuf *buf, const char *text){
    size_t add = strlen(text);
    if (buf->length + add + 1 > buf->capacity){
        size_t capacity = buf->capacity ? buf->capacity : 256;
        while (buf->length + add + 1 > capacity)
            capacity *= 2;
        char *next = realloc(buf->text, capacity);
        assert(next != NULL);
        buf->text = next;
        buf->capacity = capacity;
    }
    memcpy(buf->text + buf->length, text, add + 1);
    buf->length += add;
}
static void sb_printf(StrBuf *buf, const char *format, ...){
    char tmp[128];
    va_list args;
    va_start(args, format);
    int written = vsnprintf(tmp, sizeof(tmp), format, args);
    va_end(args);
    assert(written >= 0 && (size_t)written < sizeof(tmp));
    sb_puts(buf, tmp);
}
static void gen_leaf(StrBuf *buf, Rng *rng){
    static const char *names[] = {"a", "b", "c", "acc", "i"};
    if (rng_below(rng, 3) == 0)
        sb_printf(buf, "%d", (int)rng_below(rng, 13) - 3);
    else
        sb_puts(buf, names[rng_below(rng, 5)]);
}
static void gen_expr(StrBuf *buf, Rng *rng, int depth){
    uint32_t choice = depth <= 0 ? 0 : rng_below(rng, 7);
    if (choice == 0){
        gen_leaf(buf, rng);
        return;
    }
    if (choice == 1){
        sb_printf(buf, "%s(", rng_below(rng, 2) ? "-" : "!");
        gen_expr(buf, rng, depth - 1);
        sb_puts(buf, ")");
        return;
    }
    if (choice == 6){
        sb_puts(buf, "(");
        gen_leaf(buf, rng);
        sb_printf(buf, ") ^ %u", rng_below(rng, 4));
        return;
    }
    static const char *arithmetic[] = {"+", "-", "*", "/"};
    static const char *compare[] = {"<", "==", ">=", "!="};
    static const char *logical[] = {"&&", "||"};
    const char *op = NULL;
    if (choice == 2)
        op = arithmetic[rng_below(rng, 4)];
    else if (choice <= 4)
        op = compare[rng_below(rng, 4)];
    else
        op = logical[rng_below(rng, 2)];
    sb_puts(buf, "(");
    gen_expr(buf, rng, depth - 1);
    sb_printf(buf, " %s ", op);
    if (strcmp(op, "/") == 0){
        StrBuf leaf;
        memset(&leaf, 0, sizeof(leaf));
        gen_leaf(&leaf, rng);
        sb_puts(buf, "(");
        sb_puts(buf, leaf.text);
        sb_puts(buf, " * ");
        sb_puts(buf, leaf.text);
        sb_puts(buf, " + 1)");
        free(leaf.text);
    } else {
        gen_expr(buf, rng, depth - 1);
    }
    sb_puts(buf, ")");
}
static void test_randomized_differential(void){
    const char *seed_text = getenv("NOLL_MIR_DIFF_SEED");
    const char *count_text = getenv("NOLL_MIR_DIFF_COUNT");
    Rng rng;
    rng.state = seed_text ? (uint32_t)strtoul(seed_text, NULL, 10) : 20261210u;
    int count = count_text ? atoi(count_text) : 200;
    if (count < 0)
        count = 0;
    for (int iter = 0; iter < count; iter++){
        StrBuf buf;
        memset(&buf, 0, sizeof(buf));
        sb_printf(&buf, "{ let a = %d; let b = %d; let c = %d; let i = 0; let acc = 0; while (i < 3) { acc = acc + ",
            (int)rng_below(&rng, 19) - 9, (int)rng_below(&rng, 19) - 9, (int)rng_below(&rng, 19) - 9);
        gen_expr(&buf, &rng, 3);
        sb_puts(&buf, "; i = i + 1 } if (");
        gen_expr(&buf, &rng, 2);
        sb_puts(&buf, ") { acc = acc + ");
        gen_expr(&buf, &rng, 2);
        sb_puts(&buf, " } else { acc = acc - ");
        gen_expr(&buf, &rng, 2);
        sb_puts(&buf, " } acc }");
        TripleResult result = run_three(buf.text);
        int ok = result.ast_status == EVAL_OK && result.ir_status == IR_INTERPRETER_OK && result.mir_status == MIR_INTERPRETER_OK &&
            result.ast_result == result.ir_result && result.ir_result == result.mir_result;
        if (!ok)
            fprintf(stderr, "random mismatch iter=%d source=%s ast=%d/%g ir=%d/%g mir=%d/%g\n",
                iter, buf.text, (int)result.ast_status, result.ast_result,
                (int)result.ir_status, result.ir_result, (int)result.mir_status, result.mir_result);
        assert(ok);
        free(buf.text);
    }
    printf("mir randomized differential tests passed (count=%d)\n", count);
}
int main(void){
    test_arithmetic();
    test_variables_shadowing_assignments();
    test_branches_and_loops();
    test_functions_recursion_builtins();
    test_nested_captures();
    test_multiple_calls_independent();
    test_runtime_errors_and_limits();
    test_handwritten_int_operations();
    test_invalid_mir_rejected_before_execution();
    test_randomized_differential();
    {
        /* print/input through each interpreter; input() consumes one
         * stdin line per run, so each run gets a fresh redirected stdin */
        check_three("{ print(40) + 2 }", 42);
        for (int run = 0; run < 3; run++){
            FILE *file = tmpfile();
            assert(file != NULL);
            fputs("41\n", file);
            rewind(file);
            int saved = dup(0);
            assert(saved >= 0);
            assert(dup2(fileno(file), 0) >= 0);
            Stmt *stmt = parse_stmt("{ input() + 1 }");
            double value = 0.0;
            if (run == 0){
                Environment env;
                environment_init(&env);
                assert(eval_statement(stmt, &env, &value) == EVAL_OK);
                environment_free(&env);
            } else if (run == 1) {
                IrModule *module = NULL;
                assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
                assert(ir_interpret(module, &value) == IR_INTERPRETER_OK);
                ir_module_free(module);
            } else {
                IrModule *module = NULL;
                assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
                MirModule *mir = NULL;
                assert(mir_lower(module, &mir) == MIR_LOWER_OK);
                assert(mir_interpret(mir, &value) == MIR_INTERPRETER_OK);
                mir_module_free(mir);
                ir_module_free(module);
            }
            stmt_free(stmt);
            assert(dup2(saved, 0) >= 0);
            close(saved);
            fclose(file);
            assert(value == 42.0);
        }
    }
    puts("mir interpreter tests passed");
    return 0;
}
