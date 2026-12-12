#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "parser.h"
#include "tokenizer.h"
#include "ast.h"
#include "environment.h"
#include "eval.h"
#include "../runtime/noll_runtime.c"
static int nearly(double a, double b){
    return fabs(a - b) <= 1e-12 * (1.0 + fabs(b));
}
static void test_wrappers_match_libm(void){
    double xs[] = {0.0, 0.5, 1.0, -1.5, 3.25};
    for (size_t i = 0; i < sizeof(xs) / sizeof(xs[0]); i++){
        double x = xs[i];
        assert(nearly(noll_sin(x), sin(x)));
        assert(nearly(noll_cos(x), cos(x)));
        assert(nearly(noll_tan(x), tan(x)));
        assert(nearly(noll_exp(x), exp(x)));
        assert(nearly(noll_floor(x), floor(x)));
        assert(nearly(noll_ceil(x), ceil(x)));
        assert(nearly(noll_round(x), round(x)));
        assert(nearly(noll_abs(x - 1.0), fabs(x - 1.0)));
        if (x > 0){
            assert(nearly(noll_log(x), log(x)));
            assert(nearly(noll_log10(x), log10(x)));
            assert(nearly(noll_log2(x), log2(x)));
            assert(nearly(noll_sqrt(x), sqrt(x)));
        }
        if (fabs(x) <= 1.0){
            assert(nearly(noll_asin(x), asin(x)));
            assert(nearly(noll_acos(x), acos(x)));
        }
        assert(nearly(noll_atan(x), atan(x)));
    }
    assert(nearly(noll_pow(2.0, 10.0), 1024.0));
    assert(nearly(noll_pow(9.0, 0.5), 3.0));
    assert(noll_runtime_abi_version == NOLL_RUNTIME_ABI_VERSION);
    assert(NOLL_RUNTIME_ABI_VERSION == 1);
}
static void test_boundaries(void){
    assert(noll_sin(0.0) == 0.0 && !signbit(noll_sin(-0.0)) == 0);
    assert(signbit(noll_sin(-0.0)));
    assert(noll_cos(0.0) == 1.0);
    assert(noll_abs(-0.0) == 0.0 && !signbit(noll_abs(-0.0)));
    assert(noll_floor(2.5) == 2.0);
    assert(noll_floor(-2.5) == -3.0);
    assert(noll_ceil(2.1) == 3.0);
    assert(noll_ceil(-2.1) == -2.0);
    assert(noll_round(2.5) == 3.0);
    assert(noll_round(-2.5) == -3.0);
    assert(noll_round(2.4) == 2.0);
    assert(noll_sqrt(0.0) == 0.0);
    assert(noll_pow(0.0, 0.0) == 1.0);
    assert(noll_pow(5.0, 0.0) == 1.0);
    assert(isnan(noll_sqrt(-1.0)));
    assert(isnan(noll_log(-1.0)));
    assert(isnan(noll_asin(2.0)));
    assert(isnan(noll_acos(-2.0)));
    assert(isnan(noll_pow(-1.0, 0.5)));
    assert(isinf(noll_exp(1000.0)));
    assert(isnan(noll_sin(INFINITY)));
    assert(isnan(noll_cos(NAN)));
    assert(noll_log(0.0) == -INFINITY);
    assert(nearly(noll_exp(1.0), 2.718281828459045));
    assert(nearly(noll_log(2.718281828459045), 1.0));
    assert(nearly(noll_sqrt(2.0), 1.4142135623730951));
}
static double eval_ok(const char *source){
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Expr *expr = parser_parse_expression(&parser);
    assert(expr != NULL);
    Environment env;
    environment_init(&env);
    double result = 0.0;
    assert(eval_expression(expr, &env, &result) == EVAL_OK);
    environment_free(&env);
    expr_free(expr);
    return result;
}
static void test_interpreter_comparison(void){
    assert(nearly(eval_ok("sin(1)"), noll_sin(1.0)));
    assert(nearly(eval_ok("cos(1)"), noll_cos(1.0)));
    assert(nearly(eval_ok("sqrt(2)"), noll_sqrt(2.0)));
    assert(nearly(eval_ok("pow(2, 10)"), noll_pow(2.0, 10.0)));
    assert(nearly(eval_ok("floor(2.7)"), noll_floor(2.7)));
    assert(nearly(eval_ok("abs(0 - 3)"), noll_abs(-3.0)));
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, "sqrt(0 - 1)");
    parser_init(&parser, &lexer);
    Expr *expr = parser_parse_expression(&parser);
    assert(expr != NULL);
    Environment env;
    environment_init(&env);
    double result = 0.0;
    assert(eval_expression(expr, &env, &result) == EVAL_MATH_ERROR);
    assert(isnan(noll_sqrt(-1.0)));
    environment_free(&env);
    expr_free(expr);
}
static void test_runtime_io(void){
    assert(noll_print(42.0) == 42.0);
    FILE *file = tmpfile();
    assert(file != NULL);
    fputs("41\n", file);
    rewind(file);
    /* dup the temp file onto stdin for noll_input */
    int saved = dup(0);
    assert(saved >= 0);
    assert(dup2(fileno(file), 0) >= 0);
    double value = noll_input();
    assert(dup2(saved, 0) >= 0);
    close(saved);
    fclose(file);
    assert(value == 41.0);
}
static void test_alloc_free(void){
    assert(noll_alloc(0) == NULL);
    unsigned char *p = noll_alloc(16);
    assert(p != NULL);
    p[0] = 65;
    p[15] = 66;
    assert(p[0] == 65 && p[15] == 66);
    noll_free(p);
    noll_free(NULL);
}
int main(void){
    test_wrappers_match_libm();
    test_alloc_free();
    test_boundaries();
    test_interpreter_comparison();
    test_runtime_io();
    puts("noll runtime tests passed");
    return 0;
}
