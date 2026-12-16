/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../include/noll_runtime.h"
const int noll_runtime_abi_version = NOLL_RUNTIME_ABI_VERSION;
double noll_sin(double x){ return sin(x); }
double noll_cos(double x){ return cos(x); }
double noll_tan(double x){ return tan(x); }
double noll_asin(double x){ return asin(x); }
double noll_acos(double x){ return acos(x); }
double noll_atan(double x){ return atan(x); }
double noll_sqrt(double x){ return sqrt(x); }
double noll_abs(double x){ return fabs(x); }
double noll_log(double x){ return log(x); }
double noll_log10(double x){ return log10(x); }
double noll_log2(double x){ return log2(x); }
double noll_exp(double x){ return exp(x); }
double noll_floor(double x){ return floor(x); }
double noll_ceil(double x){ return ceil(x); }
double noll_round(double x){ return round(x); }
double noll_pow(double x, double y){ return pow(x, y); }
double noll_print(double x){
    printf("%.17g\n", x);
    fflush(stdout);
    return x;
}
void *noll_alloc(size_t size){
    return size ? malloc(size) : NULL;
}
void noll_free(void *pointer){
    free(pointer);
}
double noll_input(void){
    double value = 0.0;
    if (scanf("%lf", &value) != 1)
        return 0.0;
    return value;
}

/* Panic: condition false aborts with a message on stderr and
 * exit status 1. Freestanding builds keep the same contract
 * through the hosted main shim; the syscall exit is used when
 * linked -nostdlib via the driver (see _start shim). */
double noll_panic(double condition){
    if (condition == 0.0){
        fprintf(stderr, "noll: panic\n");
        fflush(stderr);
        abort();
    }
    return condition;
}
