/*
 * Small C library used by the noll driver integration tests to prove
 * that noll programs call real C functions through the System V AMD64
 * ABI. Compiled with the system C compiler by the test itself; this
 * file is never compiled as a noll test.
 */
#include <stddef.h>

int add2_i32(int a, int b) { return a + b; }
int neg_i32(int a) { return -a; }
short add_i16(short a, short b) { return (short)(a + b); }
unsigned char first_byte(const unsigned char *p) { return p[0]; }
long long add_u64(long long a, unsigned long long b) { return a + (long long)b; }
int sum6_i32(int a, int b, int c, int d, int e, int f) { return a + b + c + d + e + f; }
int sum8_i32(int a, int b, int c, int d, int e, int f, int g, int h) {
    return a + b + c + d + e + f + g + h;
}
int answer0(void) { return 42; }
int inc_i64(long long *p) { *p += 1; return (int)*p; }
long long count_gt(const long long *a, int n, long long threshold) {
    long long count = 0;
    for (int i = 0; i < n; i++)
        if (a[i] > threshold)
            count++;
    return count;
}
void fill_i64s(long long *a, int n, long long base) {
    for (int i = 0; i < n; i++)
        a[i] = base + i;
}
_Bool is_pos(long long x) { return x > 0; }
double add_f64(double a, double b) { return a + b; }
void *identity_ptr(void *p) { return p; }
