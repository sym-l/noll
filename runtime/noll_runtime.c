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
