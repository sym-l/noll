/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef NOLL_RUNTIME_H
#define NOLL_RUNTIME_H
/*
 * Runtime library for noll-generated x86-64 code. Helper symbols are
 * exported with a noll_ prefix so they can never collide with the
 * system math library; instruction selection references exactly
 * these names. Implementations are thin wrappers over libm and
 * preserve libm/IEEE behavior (NaN, infinities, signed zero, errno)
 * rather than the interpreter's error statuses, which native code
 * has no channel to report yet.
 */
#define NOLL_RUNTIME_ABI_VERSION 1
extern const int noll_runtime_abi_version;
double noll_sin(double x);
double noll_cos(double x);
double noll_tan(double x);
double noll_asin(double x);
double noll_acos(double x);
double noll_atan(double x);
double noll_sqrt(double x);
double noll_abs(double x);
double noll_log(double x);
double noll_log10(double x);
double noll_log2(double x);
double noll_exp(double x);
double noll_floor(double x);
double noll_ceil(double x);
double noll_round(double x);
double noll_pow(double x, double y);
double noll_print(double x);
#include <stddef.h>
void *noll_alloc(size_t size);
void noll_free(void *pointer);
double noll_input(void);
#endif
