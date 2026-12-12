/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
/* Real C aggregate functions compiled with the system compiler. The
 * matching noll declarations use identical layouts, so these exercise
 * the System V eightbyte classification in both directions. */
struct AggP { int64_t x, y; };
struct AggD { double a, b; };
struct AggM { int64_t i; double d; };
struct AggMD { double d; int64_t i; };
struct AggBig { int64_t a, b, c; };
union AggU { int64_t i; double d; };
typedef struct { int32_t a; int8_t b; int64_t c; } AggP3;
struct AggInner { int64_t v; };
struct AggOuter { struct AggInner inn; double d; };
struct AggArr { int64_t v[3]; };

int64_t agg_sum_p(struct AggP p){ return p.x + p.y; }
double agg_sum_d(struct AggD d){ return d.a + d.b; }
double agg_sum_m(struct AggM m){ return (double)m.i + m.d; }
struct AggP agg_make_p(int64_t a, int64_t b){ struct AggP p = {a, b}; return p; }
struct AggD agg_make_d(double a, double b){ struct AggD d = {a, b}; return d; }
struct AggMD agg_make_md(double a, int64_t b){ struct AggMD m; m.d = a; m.i = b; return m; }
int64_t agg_sum_big(struct AggBig b){ return b.a + b.b + b.c; }
struct AggBig agg_make_big(int64_t a){ struct AggBig b = {a, a + 1, a + 2}; return b; }
double agg_get_u_d(union AggU u){ return u.d; }
int64_t agg_get_u_i(union AggU u){ return u.i; }
int64_t agg_sum_p3(AggP3 p){ return (int64_t)p.a + p.b + p.c; }
int64_t agg_ret_p3_b(AggP3 p){ return p.b; }
double agg_sum_outer(struct AggOuter o){ return (double)o.inn.v + o.d; }
int64_t agg_sum_arr(struct AggArr a){ return a.v[0] + a.v[1] + a.v[2]; }
int64_t agg_sum_scalars_p(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, struct AggP p){
    return a + b + c + d + e + p.x + p.y;
}
double agg_sum_scalars_d(double a, double b, double c, double d, double e, double f, double g, struct AggD dd){
    return a + b + c + d + e + f + g + dd.a + dd.b;
}
int64_t agg_sum_two_p(struct AggP a, struct AggP b){ return a.x + a.y + b.x + b.y; }
struct AggP agg_add_p(struct AggP a, struct AggP b){ struct AggP r = {a.x + b.x, a.y + b.y}; return r; }
struct AggShape { int64_t tag; double v; };
double agg_shape_area(struct AggShape s){ return s.tag == 0 ? s.v * s.v * 3.0 : 0.0; }
struct AggShape agg_make_shape(double v){ struct AggShape s = {0, v}; return s; }
