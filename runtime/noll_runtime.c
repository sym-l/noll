/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include "../include/noll_runtime.h"
const int noll_runtime_abi_version = NOLL_RUNTIME_ABI_VERSION;
#ifndef NOLL_FREESTANDING
#include <math.h>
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
#endif

#ifdef NOLL_FREESTANDING

static const double NOLL_PI = 3.14159265358979323846;
/* Freestanding math: enough for tests and embedded use.
 * sqrt via Newton iteration on the IEEE754 bit pattern plus
 * refinement; floor/ceil/round via truncation; abs trivial.
 * Transcendentals use range-reduced Taylor/polynomial forms
 * accurate to ~1e-6 (documented, not libm-grade). */
double noll_abs(double x){ return x < 0 ? -x : x; }
double noll_floor(double x){
    if (x != x) return x;
    if (x >= 9.223372036854776e18 || x <= -9.223372036854776e18) return x;
    long long i = (long long)x;
    double d = (double)i;
    return (x < 0 && d != x) ? d - 1.0 : d;
}
double noll_ceil(double x){
    if (x != x) return x;
    if (x >= 9.223372036854776e18 || x <= -9.223372036854776e18) return x;
    long long i = (long long)x;
    double d = (double)i;
    return (x > 0 && d != x) ? d + 1.0 : d;
}
double noll_round(double x){
    return x < 0 ? -noll_floor(-x + 0.5) : noll_floor(x + 0.5);
}
double noll_sqrt(double x){
    if (x < 0) return 0.0/0.0;
    if (x == 0) return 0;
    unsigned long long bits;
    __builtin_memcpy(&bits, &x, sizeof(bits));
    bits = (bits >> 1) + 0x1ff7a3bea91b9b1bULL;
    double y;
    __builtin_memcpy(&y, &bits, sizeof(y));
    for (int i = 0; i < 5; i++)
        y = 0.5 * (y + x / y);
    return y;
}
static double noll_exp_series(double x){
    double sum = 1.0, term = 1.0;
    for (int i = 1; i < 25; i++){
        term *= x / (double)i;
        sum += term;
    }
    return sum;
}
double noll_exp(double x){
    if (x > 709) return 1.0/0.0;
    if (x < -745) return 0;
    int k = (int)(x * 1.4426950408889634); /* /ln2 truncated toward 0 enough for range split below */
    double r = x - (double)k * 0.6931471805599453;
    if (r > 0.35){ k += 1; r -= 0.6931471805599453; }
    if (r < -0.35){ k -= 1; r += 0.6931471805599453; }
    double e = noll_exp_series(r);
    while (k > 0){ e *= 2.0; k--; }
    while (k < 0){ e *= 0.5; k++; }
    return e;
}
double noll_log(double x){
    if (x <= 0) return -1.0/0.0;
    if (x == 1) return 0;
    /* frexp by bit extraction */
    unsigned long long bits;
    __builtin_memcpy(&bits, &x, sizeof(bits));
    int e = (int)((bits >> 52) & 0x7ff) - 1023;
    unsigned long long mbits = (bits & 0x000fffffffffffffULL) | (1023ULL << 52);
    double m;
    __builtin_memcpy(&m, &mbits, sizeof(m));
    if (m > 1.4142135623730951){ m *= 0.5; e += 1; }
    /* m in [1, sqrt2): log via atanh series on z=(m-1)/(m+1) is
     * already accurate, but for m close to 1 the loss is large;
     * use sqrt reduction twice for extra precision. */
    {
        double saved = m;
        (void)saved;
        m = noll_sqrt(m);
        m = noll_sqrt(m);
    }
    double z = (m - 1.0) / (m + 1.0);
    double z2 = z * z;
    double sum = z, term = z;
    for (int i = 1; i < 18; i++){
        term *= z2;
        sum += term / (double)(2 * i + 1);
    }
    return (double)e * 0.6931471805599453 + 8.0 * sum;
}
double noll_log10(double x){ return noll_log(x) * 0.4342944819032518; }
double noll_log2(double x){ return noll_log(x) * 1.4426950408889634; }
double noll_pow(double x, double y){
    if (y == 0) return 1;
    if (x == 0) return 0;
    long long iy = (long long)y;
    if ((double)iy == y){
        double r = 1.0;
        unsigned long long n = iy < 0 ? (unsigned long long)(-iy) : (unsigned long long)iy;
        double base = x;
        while (n){
            if (n & 1) r *= base;
            base *= base;
            n >>= 1;
        }
        return iy < 0 ? 1.0 / r : r;
    }
    if (x < 0) return 0.0/0.0;
    return noll_exp(y * noll_log(x));
}
static double noll_reduce_angle(double x){
    double twopi = 2.0 * NOLL_PI;
    double k = noll_floor(x / twopi + 0.5);
    return x - k * twopi;
}
double noll_sin(double x){
    double r = noll_reduce_angle(x);
    double r2 = r * r;
    double term = r, sum = r;
    for (int i = 1; i < 12; i++){
        term *= -r2 / ((double)(2 * i) * (double)(2 * i + 1));
        sum += term;
    }
    return sum;
}
double noll_cos(double x){
    double r = noll_reduce_angle(x);
    double r2 = r * r;
    double term = 1.0, sum = 1.0;
    for (int i = 1; i < 12; i++){
        term *= -r2 / ((double)(2 * i - 1) * (double)(2 * i));
        sum += term;
    }
    return sum;
}
double noll_tan(double x){
    double c = noll_cos(x);
    if (c == 0) return 1.0/0.0;
    return noll_sin(x) / c;
}
double noll_asin(double x){
    if (x < -1 || x > 1) return 0.0/0.0;
    if (x == 1) return NOLL_PI / 2;
    if (x == -1) return -NOLL_PI / 2;
    return noll_atan(x / noll_sqrt(1 - x * x));
}
double noll_acos(double x){
    if (x < -1 || x > 1) return 0.0/0.0;
    return NOLL_PI / 2 - noll_asin(x);
}
double noll_atan(double x){
    int neg = 0;
    if (x < 0){ neg = 1; x = -x; }
    int inv = 0;
    if (x > 1){ inv = 1; x = 1.0 / x; }
    for (int rep = 0; rep < 2; rep++)
        x = x / (1.0 + noll_sqrt(1.0 + x * x));
    double x2 = x * x;
    double term = x, sum = x;
    for (int i = 1; i < 20; i++){
        term *= -x2;
        sum += term / (double)(2 * i + 1);
    }
    sum *= 4.0;
    if (inv) sum = NOLL_PI / 2 - sum;
    return neg ? -sum : sum;
}

/* Minimal string-length helper (no libc strlen in freestanding). */
static unsigned long noll_strlen(const char *s){
    unsigned long n = 0;
    while (s[n])
        n++;
    return n;
}
/* Freestanding Linux x86-64: no libc. syscalls go through
 * inline asm; print formats with a small %g-like converter,
 * input reads one line with read(2) and strtod-free parsing. */
static long noll_syscall_write(const char *buf, unsigned long len){
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"((long)1), "D"((long)1), "S"(buf), "d"(len) : "rcx", "r11", "memory");
    return ret;
}
static long noll_syscall_read(char *buf, unsigned long len){
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"((long)0), "D"((long)0), "S"(buf), "d"(len) : "rcx", "r11", "memory");
    return ret;
}
static void noll_sys_exit(int code){
    __asm__ volatile("syscall" :: "a"((long)60), "D"((long)code) : "rcx", "r11", "memory");
    __builtin_unreachable();
}
static void noll_write_str(const char *s){
    (void)noll_syscall_write(s, noll_strlen(s));
}
static void noll_write_double(double x){
    char buf[64];
    int pos = 0;
    if (x != x){
        noll_write_str("nan\n");
        return;
    }
    if (x < 0){
        buf[pos++] = '-';
        x = -x;
    }
    unsigned long long ip = (unsigned long long)x;
    double frac = x - (double)ip;
    char rev[32];
    int r = 0;
    if (ip == 0)
        rev[r++] = '0';
    while (ip){
        rev[r++] = (char)('0' + (ip % 10));
        ip /= 10;
    }
    while (r > 0)
        buf[pos++] = rev[--r];
    if (frac > 0.0){
        buf[pos++] = '.';
        for (int i = 0; i < 15 && frac > 0.0; i++){
            frac *= 10.0;
            int digit = (int)frac;
            if (digit < 0) digit = 0;
            if (digit > 9) digit = 9;
            buf[pos++] = (char)('0' + digit);
            frac -= (double)digit;
        }
    }
    buf[pos++] = '\n';
    buf[pos] = '\0';
    noll_write_str(buf);
}
double noll_print(double x){
    noll_write_double(x);
    return x;
}
void *noll_alloc(size_t size){
    /* Freestanding: mmap-style bump over a static arena is out of
     * scope; return NULL so callers handle failure explicitly. */
    (void)size;
    return (void *)0;
}
void noll_free(void *pointer){
    (void)pointer;
}
double noll_input(void){
    char buf[256];
    long got = noll_syscall_read(buf, sizeof(buf) - 1);
    if (got <= 0)
        return 0.0;
    buf[got] = '\0';
    char *p = buf;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    int neg = 0;
    if (*p == '-'){ neg = 1; p++; }
    else if (*p == '+') p++;
    double value = 0.0;
    int any = 0;
    while (*p >= '0' && *p <= '9'){ any = 1; value = value * 10.0 + (double)(*p - '0'); p++; }
    if (*p == '.'){
        p++;
        double scale = 0.1;
        while (*p >= '0' && *p <= '9'){ any = 1; value += (double)(*p - '0') * scale; scale *= 0.1; p++; }
    }
    if (!any)
        return 0.0;
    return neg ? -value : value;
}
double noll_panic(double condition){
    if (condition == 0.0){
        noll_write_str("noll: panic\n");
        noll_sys_exit(1);
    }
    return condition;
}
#else
#include <stdio.h>
#include <stdlib.h>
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
/* Panic: false condition aborts with a message on stderr. */
double noll_panic(double condition){
    if (condition == 0.0){
        fprintf(stderr, "noll: panic\n");
        fflush(stderr);
        abort();
    }
    return condition;
}
#endif
