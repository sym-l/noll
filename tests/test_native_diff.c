#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) && defined(__linux__)
#include <sys/wait.h>
#include <unistd.h>
#include "parser.h"
#include "tokenizer.h"
#include "ast.h"
#include "environment.h"
#include "eval.h"
#include "ir.h"
#include "ir_lower.h"
#include "ir_interpreter.h"
#include "ir_opt.h"
#include "mir.h"
#include "mir_lower.h"
#include "mir_interpreter.h"
#include "driver.h"
#include "../runtime/noll_runtime.c"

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

typedef struct {
    EvalStatus ast_status;
    IrInterpreterStatus ir_status;
    IrInterpreterStatus opt_status;
    MirInterpreterStatus mir_status;
    double ast_result;
    double ir_result;
    double opt_result;
    double mir_result;
} AllResults;
static int near_value(double a, double b){
    return fabs(a - b) <= 1e-9 * (1.0 + fabs(b));
}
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
static AllResults run_interpreters(const char *source){
    Stmt *stmt = parse_stmt(source);
    AllResults out;
    memset(&out, 0, sizeof(out));
    Environment env;
    environment_init(&env);
    out.ast_status = eval_statement(stmt, &env, &out.ast_result);
    environment_free(&env);
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    out.ir_status = ir_interpret(module, &out.ir_result);
    IrOptOptions opts = ir_opt_default_options();
    IrModule *optimized = NULL;
    assert(ir_optimize_module(module, &opts, &optimized) == IR_OPT_OK);
    out.opt_status = ir_interpret(optimized, &out.opt_result);
    ir_module_free(optimized);
    MirModule *mir = NULL;
    assert(mir_lower(module, &mir) == MIR_LOWER_OK);
    out.mir_status = mir_interpret(mir, &out.mir_result);
    mir_module_free(mir);
    ir_module_free(module);
    stmt_free(stmt);
    return out;
}
static void tmp_path(char *buffer, size_t capacity, const char *name){
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0])
        dir = "/tmp";
    snprintf(buffer, capacity, "%s/%s", dir, name);
}
static int run_command_status(const char *command){
    int status = system(command);
    if (status == -1)
        return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
static void save_failure(const char *source, unsigned seed, int iteration, const char *detail){
    char path[512];
    char name[128];
    snprintf(name, sizeof(name), "noll_native_fail_%u_%d.noll", seed, iteration);
    tmp_path(path, sizeof(path), name);
    FILE *file = fopen(path, "wb");
    if (file){
        fputs(source, file);
        fclose(file);
    }
    fprintf(stderr, "NATIVE DIFF FAILURE seed=%u iter=%d detail=%s\nsource=%s\nsaved=%s\n", seed, iteration, detail, source, path);
}
static int native_run_source(const char *source, unsigned seed, int iteration, double *out_value){
    char src_path[512];
    char exe_path[1024];
    char capture_path[512];
    char name[128];
    snprintf(name, sizeof(name), "noll_native_%u_%d.noll", seed, iteration);
    tmp_path(src_path, sizeof(src_path), name);
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    tmp_path(capture_path, sizeof(capture_path), "noll_native_out.txt");
    FILE *file = fopen(src_path, "wb");
    if (!file)
        return 0;
    fputs(source, file);
    fclose(file);
    NollDriverOptions options;
    memset(&options, 0, sizeof(options));
    options.optimize = 1;
    options.input_path = src_path;
    options.output_path = exe_path;
    NollDriverDiagnostic diag;
    NollDriverStatus status = noll_driver_compile(&options, &diag);
    if (status != NOLL_DRIVER_OK){
        char detail[256];
        snprintf(detail, sizeof(detail), "compile failed stage=%s status=%d msg=%s", noll_driver_stage_string(diag.stage), (int)status, diag.message ? diag.message : "?");
        save_failure(source, seed, iteration, detail);
        return 0;
    }
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "%s > %s", exe_path, capture_path);
    if (run_command_status(cmd) != 0){
        save_failure(source, seed, iteration, "native executable exited nonzero");
        return 0;
    }
    file = fopen(capture_path, "rb");
    if (!file)
        return 0;
    char buffer[256];
    size_t length = fread(buffer, 1, sizeof(buffer) - 1, file);
    buffer[length] = '\0';
    fclose(file);
    char *end = NULL;
    *out_value = strtod(buffer, &end);
    if (end == buffer)
        return 0;
    remove(src_path);
    remove(exe_path);
    return 1;
}
static void check_program(const char *source, double expected, unsigned seed, int iteration){
    AllResults results = run_interpreters(source);
    int ok = results.ast_status == EVAL_OK && results.ir_status == IR_INTERPRETER_OK &&
             results.opt_status == IR_INTERPRETER_OK && results.mir_status == MIR_INTERPRETER_OK &&
             near_value(results.ast_result, expected) && near_value(results.ir_result, expected) &&
             near_value(results.opt_result, expected) && near_value(results.mir_result, expected);
    if (!ok){
        char detail[512];
        snprintf(detail, sizeof(detail), "interpreter mismatch ast=%d/%g ir=%d/%g opt=%d/%g mir=%d/%g expected=%g",
                 (int)results.ast_status, results.ast_result, (int)results.ir_status, results.ir_result,
                 (int)results.opt_status, results.opt_result, (int)results.mir_status, results.mir_result, expected);
        save_failure(source, seed, iteration, detail);
    }
    assert(ok);
    double native = 0.0;
    if (!native_run_source(source, seed, iteration, &native) || !near_value(native, expected)){
        char detail[256];
        snprintf(detail, sizeof(detail), "native mismatch native=%g expected=%g", native, expected);
        save_failure(source, seed, iteration, detail);
    }
    assert(near_value(native, expected));
}
static void test_corpus(void){
    static const struct { const char *source; double expected; } corpus[] = {
        {"42", 42},
        {"{ 2 + 3 * 4 - 1 }", 13},
        {"{ -5 + +3 }", -2},
        {"{ 7 / 2 }", 3.5},
        {"{ 2 ^ 10 }", 1024},
        {"{ let x = 1; { let x = 2 }; x }", 1},
        {"{ let x = 1; { x = 2 }; x }", 2},
        {"{ let x = 3; { let y = x + 1; { let x = y * 2 }; x } }", 3},
        {"{ let x = 5; if (x > 3) { x = 1 } else { x = 2 } x }", 1},
        {"{ let x = 2; if (x == 1) { x = 10 } else if (x == 2) { x = 20 } else { x = 30 } x }", 20},
        {"{ let i = 0; let acc = 0; while (i < 5) { acc = acc + i; i = i + 1 } acc }", 10},
        {"{ let x = 1 < 2 == true; let y = !false && true || false; x + y }", 2},
        {"{ false && (1 / 0) }", 0},
        {"{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(6) }", 720},
        {"{ fn fib(n) { if (n < 2) { return n } return fib(n - 1) + fib(n - 2) } fib(10) }", 55},
        {"{ fn inc(x) { return x + 1 } inc(inc(inc(41))) }", 44},
        {"{ pow(2, 10) + sqrt(49) }", 1031},
        {"{ sin(0) + cos(0) + abs(0 - 5) }", 6},
        {"{ let c = 0; fn inc() { c = c + 1; return c } inc() + inc() + inc() }", 6},
        {"{ fn f(a, b, c, d, e, g, h, i, j, k) { return a + b + c + d + e + g + h + i + j + k } f(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) }", 55},
        {"{ fn even(n) { if (n == 0) { return 1 } return odd(n - 1) } fn odd(n) { if (n == 0) { return 0 } return even(n - 1) } even(10) }", 1},
        {"{ 1.5 * 2 + 0.5 }", 3.5},
        {"{ let x = 5; -x * 2 }", -10},
        {"{ let c = 0; fn inc() { c = c + 1; return c } inc(); inc(); c = 10; inc() }", 11},
        {"{ let c = 0; fn inc() { c = c + 1; return c } fn get() { return c } inc(); inc(); get() }", 2},
        {"{ let a = 1; let b = 2; fn sum() { return a + b } a = 10; b = 20; sum() }", 30},
        {"{ let v = 7; fn mid() { fn leaf() { return v } return leaf() } v = 42; mid() }", 42},
        {"{ fn outer() { fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } return fact(5) } outer() }", 120},
        {"{ fn make(start) { let c = start; fn inc() { c = c + 1; return c } inc() } make(10) + make(100) }", 112},
        {"{ let c = 100; fn add(x) { c = c + x; return c } add(1) + add(2) }", 204},
        {"{ let c = 5; fn set(x) { c = x; return c } set(9) }", 9},
        {"{ let c = 0; fn inc() { c = c + 1; return c } fn get() { return c } inc(); c = 50; get() }", 50}
    };
    for (size_t i = 0; i < sizeof(corpus) / sizeof(corpus[0]); i++)
        check_program(corpus[i].source, corpus[i].expected, 424242u, (int)i);
    /* large expression / spill-heavy: 50 product terms */
    char large[16384];
    strcpy(large, "{ ");
    double expected = 0.0;
    for (int i = 0; i < 50; i++){
        char part[64];
        snprintf(part, sizeof(part), "let v%d = %d; ", i, i + 1);
        strcat(large, part);
    }
    for (int i = 0; i < 50; i++){
        char part[64];
        snprintf(part, sizeof(part), "%sv%d * v%d", i ? " + " : "", i, i);
        strcat(large, part);
        double v = (double)(i + 1);
        expected += v * v;
    }
    strcat(large, " }");
    check_program(large, expected, 424242u, 1000);
    /* large constant pool: 40 distinct float constants */
    char pool_source[8192];
    strcpy(pool_source, "{ ");
    double pool_expected = 0.0;
    for (int i = 0; i < 40; i++){
        char part[64];
        snprintf(part, sizeof(part), "%s%d.%d", i ? " + " : "", i, i * 7 % 10);
        strcat(pool_source, part);
        pool_expected += (double)i + (double)(i * 7 % 10) / 10.0;
    }
    strcat(pool_source, " }");
    check_program(pool_source, pool_expected, 424242u, 1001);
    /* branch-heavy nested ifs */
    check_program("{ let x = 7; if (x > 10) { x = 1 } else if (x > 5) { if (x > 6) { x = 3 } else { x = 2 } } else { x = 0 } x }", 3, 424242u, 1002);
}
static void test_escaping_closure_rejected(void){
    char src_path[512];
    char exe_path[1024];
    tmp_path(src_path, sizeof(src_path), "noll_native_escape.noll");
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    FILE *file = fopen(src_path, "wb");
    assert(file != NULL);
    fputs("{ fn make() { let c = 1; fn get() { return c } return get } make() }", file);
    fclose(file);
    NollDriverOptions options;
    memset(&options, 0, sizeof(options));
    options.optimize = 1;
    options.input_path = src_path;
    options.output_path = exe_path;
    NollDriverDiagnostic diag;
    NollDriverStatus status = noll_driver_compile(&options, &diag);
    assert(status != NOLL_DRIVER_OK);
    remove(src_path);
}
static void test_semantic_divergence(void){
    AllResults results = run_interpreters("{ 1 / 0 }");
    assert(results.ast_status == EVAL_DIVISION_BY_ZERO);
    assert(results.ir_status == IR_INTERPRETER_RUNTIME_ERROR);
    assert(results.mir_status == MIR_INTERPRETER_RUNTIME_ERROR);
    double native = 0.0;
    assert(native_run_source("{ 1 / 0 }", 777u, 0, &native));
    assert(isinf(native));
    assert(isnan(sqrt(-1.0)));
    assert(isnan(noll_sqrt(-1.0)));
}
static void test_randomized(void){
    const char *seed_text = getenv("NOLL_NATIVE_DIFF_SEED");
    const char *count_text = getenv("NOLL_NATIVE_DIFF_COUNT");
    unsigned seed = seed_text ? (unsigned)strtoul(seed_text, NULL, 10) : 987654321u;
    int count = count_text ? atoi(count_text) : 40;
    if (count < 0)
        count = 0;
    Rng rng;
    rng.state = seed ? seed : 1u;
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
        AllResults results = run_interpreters(buf.text);
        int ok = results.ast_status == EVAL_OK && results.ir_status == IR_INTERPRETER_OK &&
                 results.opt_status == IR_INTERPRETER_OK && results.mir_status == MIR_INTERPRETER_OK &&
                 near_value(results.ast_result, results.ir_result) &&
                 near_value(results.ir_result, results.opt_result) &&
                 near_value(results.opt_result, results.mir_result);
        if (!ok){
            save_failure(buf.text, seed, iter, "interpreter disagreement on generated program");
        }
        assert(ok);
        double native = 0.0;
        int native_ok = native_run_source(buf.text, seed, iter, &native);
        if (!native_ok || !near_value(native, results.ast_result)){
            char detail[256];
            snprintf(detail, sizeof(detail), "native mismatch native=%g interp=%g ok=%d", native, results.ast_result, native_ok);
            save_failure(buf.text, seed, iter, detail);
        }
        assert(native_ok && near_value(native, results.ast_result));
        free(buf.text);
    }
    printf("native randomized differential tests passed (seed=%u count=%d)\n", seed, count);
}
int main(void){
    test_corpus();
    test_semantic_divergence();
    test_escaping_closure_rejected();
    test_randomized();
    puts("native differential tests passed");
    return 0;
}
#else
int main(void){
    puts("native differential tests skipped (unsupported platform)");
    return 0;
}
#endif
