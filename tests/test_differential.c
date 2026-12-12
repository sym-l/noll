#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "parser.h"
#include "tokenizer.h"
#include "ast.h"
#include "environment.h"
#include "eval.h"
#include "semantic.h"
#include "ir.h"
#include "ir_lower.h"
#include "ir_validate.h"
#include "ir_interpreter.h"
#include "ir_opt.h"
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
typedef struct {
    Rng rng;
    StrBuf out;
    int loop_counter;
} Gen;
static const char *const var_names[] = {"a", "b", "x", "y", "total"};
static void gen_expr(Gen *gen, int depth);
static void gen_stmt(Gen *gen, int depth);
static void gen_expr(Gen *gen, int depth){
    uint32_t choice = rng_below(&gen->rng, 100);
    if (depth <= 0 || choice < 35){
        uint32_t term = rng_below(&gen->rng, 10);
        if (term < 5){
            sb_printf(&gen->out, "%u", rng_below(&gen->rng, 7));
        } else if (term == 5){
            sb_puts(&gen->out, rng_below(&gen->rng, 2) ? "0.5" : "1.5");
        } else if (term < 9){
            sb_puts(&gen->out, var_names[rng_below(&gen->rng, 5)]);
        } else {
            sb_printf(&gen->out, "down(%u)", rng_below(&gen->rng, 4));
        }
        return;
    }
    uint32_t kind = rng_below(&gen->rng, 10);
    if (kind == 8){
        const char *ops[] = {"-", "!", "+"};
        sb_puts(&gen->out, ops[rng_below(&gen->rng, 3)]);
        sb_puts(&gen->out, "(");
        gen_expr(gen, depth - 1);
        sb_puts(&gen->out, ")");
        return;
    }
    if (kind == 9){
        uint32_t call = rng_below(&gen->rng, 3);
        if (call == 0){
            sb_puts(&gen->out, "helper(");
            gen_expr(gen, depth - 1);
            sb_puts(&gen->out, ")");
        } else if (call == 1){
            sb_puts(&gen->out, "abs(");
            gen_expr(gen, depth - 1);
            sb_puts(&gen->out, ")");
        } else {
            sb_puts(&gen->out, "sqrt(abs(");
            gen_expr(gen, depth - 1);
            sb_puts(&gen->out, "))");
        }
        return;
    }
    const char *ops[] = {"+", "-", "*", "/", "<", "==", "&&", "||"};
    const char *op = ops[rng_below(&gen->rng, 8)];
    sb_puts(&gen->out, "(");
    gen_expr(gen, depth - 1);
    sb_puts(&gen->out, op);
    if (strcmp(op, "/") == 0){
        sb_puts(&gen->out, "(abs(");
        gen_expr(gen, depth - 1);
        sb_puts(&gen->out, ")+1)");
    } else {
        gen_expr(gen, depth - 1);
    }
    sb_puts(&gen->out, ")");
}
static void gen_stmt(Gen *gen, int depth){
    uint32_t choice = rng_below(&gen->rng, depth >= 2 ? 2 : 4);
    if (choice == 0){
        sb_puts(&gen->out, var_names[rng_below(&gen->rng, 5)]);
        sb_puts(&gen->out, " = ");
        gen_expr(gen, 2);
        sb_puts(&gen->out, "; ");
        return;
    }
    if (choice == 1){
        gen_expr(gen, 1);
        sb_puts(&gen->out, "; ");
        return;
    }
    if (choice == 2){
        sb_puts(&gen->out, "if (");
        gen_expr(gen, 1);
        sb_puts(&gen->out, ") { ");
        int then_count = 1 + (int)rng_below(&gen->rng, 2);
        for (int i = 0; i < then_count; i++)
            gen_stmt(gen, depth + 1);
        sb_puts(&gen->out, "} else { ");
        int else_count = 1 + (int)rng_below(&gen->rng, 2);
        for (int i = 0; i < else_count; i++)
            gen_stmt(gen, depth + 1);
        sb_puts(&gen->out, "} ");
        return;
    }
    int loop_id = gen->loop_counter++;
    sb_printf(&gen->out, "{ let li%d = 0; while (li%d < %u) { ", loop_id, loop_id, rng_below(&gen->rng, 5));
    int body_count = 1 + (int)rng_below(&gen->rng, 2);
    for (int i = 0; i < body_count; i++)
        gen_stmt(gen, depth + 1);
    sb_printf(&gen->out, "li%d = li%d + 1; } } ", loop_id, loop_id);
}
static StrBuf gen_program(Rng *rng){
    Gen gen;
    memset(&gen, 0, sizeof(gen));
    gen.rng = *rng;
    sb_puts(&gen.out, "{ fn helper(x) = x * 2 + 1; fn down(n) { if (n == 0) { return 0 } return down(n - 1) + 1 } ");
    sb_printf(&gen.out, "let a = %u; let b = %u; let x = %u; let y = %u; let total = 0; ",
        rng_below(rng, 7), rng_below(rng, 7), rng_below(rng, 7), rng_below(rng, 7));
    int statements = 3 + (int)rng_below(rng, 4);
    for (int i = 0; i < statements; i++)
        gen_stmt(&gen, 0);
    gen_expr(&gen, 2);
    sb_puts(&gen.out, " }");
    *rng = gen.rng;
    return gen.out;
}
typedef enum {
    OUT_OK,
    OUT_RUNTIME,
    OUT_LOOP,
    OUT_RECURSION,
    OUT_OTHER
} OutcomeKind;
static OutcomeKind category_ast(EvalStatus status){
    switch (status){
    case EVAL_OK: return OUT_OK;
    case EVAL_LOOP_LIMIT: return OUT_LOOP;
    case EVAL_RECURSION_LIMIT: return OUT_RECURSION;
    case EVAL_DIVISION_BY_ZERO:
    case EVAL_MATH_ERROR:
        return OUT_RUNTIME;
    default:
        return OUT_OTHER;
    }
}
static OutcomeKind category_ir(IrInterpreterStatus status){
    switch (status){
    case IR_INTERPRETER_OK: return OUT_OK;
    case IR_INTERPRETER_LOOP_LIMIT: return OUT_LOOP;
    case IR_INTERPRETER_RECURSION_LIMIT: return OUT_RECURSION;
    case IR_INTERPRETER_RUNTIME_ERROR: return OUT_RUNTIME;
    default:
        return OUT_OTHER;
    }
}
static Stmt *parse_or_null(const char *source){
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Stmt *stmt = parser_parse_statement(&parser);
    if (stmt && parser.current.kind != TOKEN_EOF){
        stmt_free(stmt);
        return NULL;
    }
    return stmt;
}
static OutcomeKind run_ast(const char *source, double *value){
    Stmt *stmt = parse_or_null(source);
    assert(stmt != NULL);
    Environment env;
    double result = 0.0;
    environment_init(&env);
    EvalStatus status = eval_statement(stmt, &env, &result);
    environment_free(&env);
    stmt_free(stmt);
    *value = result;
    return category_ast(status);
}
static OutcomeKind run_ir(const char *source, int optimized, double *value){
    Stmt *stmt = parse_or_null(source);
    assert(stmt != NULL);
    SemanticStatus semantic = semantic_analyze(stmt);
    if (semantic != SEMANTIC_OK){
        fprintf(stderr, "semantic rejected generated program: %s\n%s\n", semantic_status_string(semantic), source);
        assert(semantic == SEMANTIC_OK);
    }
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    IrModule *engine_module = module;
    IrModule *optimized_module = NULL;
    if (optimized){
        assert(ir_optimize_module(module, NULL, &optimized_module) == IR_OPT_OK);
        engine_module = optimized_module;
    }
    assert(ir_validate(engine_module) == IR_VALID_OK);
    double result = 0.0;
    IrInterpreterStatus status = ir_interpret(engine_module, &result);
    *value = result;
    ir_module_free(optimized_module);
    ir_module_free(module);
    stmt_free(stmt);
    return category_ir(status);
}
static void report_failure(unsigned int seed, int iteration, const char *source, const char *engine, OutcomeKind kind, double value){
    fprintf(stderr, "differential failure seed=%u iteration=%d engine=%s kind=%d value=%.17g\nsource:\n%s\n", seed, iteration, engine, (int)kind, value, source);
}
static void test_malformed_robustness(Rng *rng){
    for (int iter = 0; iter < 1000; iter++){
        char source[64];
        size_t length = rng_below(rng, 49);
        for (size_t i = 0; i < length; i++)
            source[i] = (char)(32 + rng_below(rng, 95));
        source[length] = '\0';
        Stmt *stmt = parse_or_null(source);
        if (stmt){
            if (semantic_analyze(stmt) == SEMANTIC_OK){
                IrModule *module = NULL;
                if (ir_lower_statement(stmt, &module) == IR_LOWER_OK){
                    if (ir_validate(module) == IR_VALID_OK){
                        double result = 0.0;
                        (void)ir_interpret(module, &result);
                    }
                    ir_module_free(module);
                }
            }
            stmt_free(stmt);
        }
    }
}
static void test_fixed_closure_programs(unsigned int seed){
    const char *sources[] = {
        "{ let c = 0; fn inc() { c = c + 1; return c } inc(); inc(); c }",
        "{ fn make() { let c = 0; fn inc() { c = c + 1; return c } inc(); inc(); return inc() } make() }",
        "{ fn outer(x) { fn inner() { return x } return inner() } outer(42) }"
    };
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++){
        double ast_value = 0.0;
        double ir_value = 0.0;
        double opt_value = 0.0;
        OutcomeKind ast_kind = run_ast(sources[i], &ast_value);
        OutcomeKind ir_kind = run_ir(sources[i], 0, &ir_value);
        OutcomeKind opt_kind = run_ir(sources[i], 1, &opt_value);
        if (ast_kind != ir_kind || ir_kind != opt_kind || ast_value != ir_value || ast_value != opt_value){
            report_failure(seed, -(int)i - 1, sources[i], "ast", ast_kind, ast_value);
            report_failure(seed, -(int)i - 1, sources[i], "ir", ir_kind, ir_value);
            report_failure(seed, -(int)i - 1, sources[i], "optimized", opt_kind, opt_value);
            assert(0);
        }
    }
}
int main(void){
    unsigned int seed = 12345u;
    const char *seed_env = getenv("NOLL_DIFF_SEED");
    if (seed_env && seed_env[0])
        seed = (unsigned int)strtoul(seed_env, NULL, 10);
    int count = 200;
    const char *count_env = getenv("NOLL_DIFF_COUNT");
    if (count_env && count_env[0]){
        long parsed = strtol(count_env, NULL, 10);
        if (parsed > 0)
            count = parsed > 5000 ? 5000 : (int)parsed;
    }
    Rng rng;
    rng.state = seed ? seed : 1u;
    for (int iter = 0; iter < count; iter++){
        StrBuf program = gen_program(&rng);
        double ast_value = 0.0;
        double ir_value = 0.0;
        double opt_value = 0.0;
        OutcomeKind ast_kind = run_ast(program.text, &ast_value);
        OutcomeKind ir_kind = run_ir(program.text, 0, &ir_value);
        OutcomeKind opt_kind = run_ir(program.text, 1, &opt_value);
        int ok = ast_kind == ir_kind && ir_kind == opt_kind;
        if (ok && ast_kind == OUT_OK){
            double scale = fmax(1.0, fmax(fabs(ast_value), fabs(ir_value)));
            ok = isfinite(ast_value) && isfinite(ir_value) && isfinite(opt_value) &&
                 fabs(ast_value - ir_value) <= 1e-9 * scale &&
                 fabs(ast_value - opt_value) <= 1e-9 * scale;
        }
        if (!ok){
            report_failure(seed, iter, program.text, "ast", ast_kind, ast_value);
            report_failure(seed, iter, program.text, "ir", ir_kind, ir_value);
            report_failure(seed, iter, program.text, "optimized", opt_kind, opt_value);
            assert(ok);
        }
        free(program.text);
    }
    test_fixed_closure_programs(seed);
    test_malformed_robustness(&rng);
    printf("differential tests passed (seed=%u count=%d malformed=1000)\n", seed, count);
    return 0;
}
