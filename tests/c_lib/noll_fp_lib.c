/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
/* Real C function-pointer fixtures compiled with the system
 * compiler. Both directions cross the ABI boundary: noll passes
 * its own functions to C (which calls them), and C hands its
 * function pointers to noll (which calls them back). */
typedef int64_t (*FpBinop)(int64_t, int64_t);
typedef double (*FpDbl)(double);
struct FpP { int64_t x, y; };

static int64_t fp_c_add(int64_t a, int64_t b){ return a + b; }
static int64_t fp_c_mul(int64_t a, int64_t b){ return a * b; }
static double fp_c_dbl(double x){ return x * 2.0; }

int64_t fp_apply(FpBinop f, int64_t x, int64_t y){ return f(x, y); }
FpBinop fp_get_c_add(void){ return fp_c_add; }
FpBinop fp_get_c_mul(void){ return fp_c_mul; }
double fp_apply_d(FpDbl f, double x){ return f(x); }
FpDbl fp_get_c_dbl(void){ return fp_c_dbl; }
int64_t fp_sum_via(FpBinop f, struct FpP p){ return f(p.x, p.y); }
struct FpP fp_make_via(FpBinop f, int64_t x, int64_t y){
    struct FpP p = {f(x, y), f(x, 1)};
    return p;
}
