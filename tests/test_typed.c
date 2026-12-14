/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "eval.h"
#include "ir_interpreter.h"
#include "ir_lower.h"
#include "mir_interpreter.h"
#include "mir_lower.h"
#include "parser.h"
#include "noll_types.h"
#include "tokenizer.h"
#include "typecheck.h"
static Stmt *parse_stmt(const char *source){
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Stmt **items = NULL;
    size_t count = 0;
    while (parser.current.kind != TOKEN_EOF){
        Stmt *next = parser_parse_statement(&parser);
        assert(next != NULL);
        items = realloc(items, (count + 1) * sizeof(*items));
        assert(items != NULL);
        items[count++] = next;
    }
    assert(count > 0);
    if (count == 1){
        Stmt *only = items[0];
        free(items);
        return only;
    }
    Stmt *block = stmt_block(items, count);
    assert(block != NULL);
    return block;
}
static void check_typecheck(const char *source, TypecheckStatus expected){
    Stmt *stmt = parse_stmt(source);
    TypeDiagnostic diag;
    TypecheckStatus status = typecheck_statement(stmt, &diag);
    if (status != expected){
        char exp_buf[64];
        char act_buf[64];
        noll_type_ref_format(diag.expected, exp_buf, sizeof(exp_buf));
        noll_type_ref_format(diag.actual, act_buf, sizeof(act_buf));
        fprintf(stderr, "TYPEFAIL %s got=%d exp=%d expected_type=%s actual_type=%s\n",
                source, (int)status, (int)expected, exp_buf, act_buf);
    }
    assert(status == expected);
    stmt_free(stmt);
}
static void check_three(const char *source, double expected){
    Stmt *stmt = parse_stmt(source);
    TypeDiagnostic diag;
    assert(typecheck_statement(stmt, &diag) == TYPECHECK_OK);
    Environment env;
    environment_init(&env);
    double ast_result = 0.0;
    EvalStatus ast_status = eval_statement(stmt, &env, &ast_result);
    environment_free(&env);
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    double ir_result = 0.0;
    IrInterpreterStatus ir_status = ir_interpret(module, &ir_result);
    MirModule *mir = NULL;
    assert(mir_lower(module, &mir) == MIR_LOWER_OK);
    double mir_result = 0.0;
    MirInterpreterStatus mir_status = mir_interpret(mir, &mir_result);
    if (!(ast_status == EVAL_OK && ir_status == IR_INTERPRETER_OK &&
          mir_status == MIR_INTERPRETER_OK && ast_result == expected &&
          ir_result == expected && mir_result == expected))
        fprintf(stderr, "TRIPLEFAIL %s ast=%f/%d ir=%f/%d mir=%f/%d exp=%f\n",
                source, ast_result, (int)ast_status, ir_result, (int)ir_status,
                mir_result, (int)mir_status, expected);
    assert(ast_status == EVAL_OK);
    assert(ir_status == IR_INTERPRETER_OK);
    assert(mir_status == MIR_INTERPRETER_OK);
    assert(ast_result == expected);
    assert(ir_result == expected);
    assert(mir_result == expected);
    mir_module_free(mir);
    ir_module_free(module);
    stmt_free(stmt);
}
static void test_type_names(void){
    assert(noll_type_from_name("i64", 3) == NOLL_TYPE_I64);
    assert(noll_type_from_name("f64", 3) == NOLL_TYPE_F64);
    assert(noll_type_from_name("u32", 3) == NOLL_TYPE_U32);
    assert(noll_type_from_name("nope", 4) == NOLL_TYPE_INVALID);
    assert(noll_type_is_integer(NOLL_TYPE_U64));
    assert(noll_type_is_signed(NOLL_TYPE_I32));
    assert(!noll_type_is_signed(NOLL_TYPE_U32));
    assert(noll_type_is_float(NOLL_TYPE_F32));
    assert(noll_type_size(NOLL_TYPE_I64) == 8);
    assert(noll_type_size(NOLL_TYPE_I16) == 2);
    assert(noll_type_lowering_supported(NOLL_TYPE_I64));
    assert(noll_type_lowering_supported(NOLL_TYPE_I32));
}
static void test_typechecking(void){
    check_typecheck("{ let x: i64 = 5; x }", TYPECHECK_OK);
    check_typecheck("{ let x: i64 = 5.5; x }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: f64 = 5; x }", TYPECHECK_OK);
    check_typecheck("{ let x: f64 = 5; let y: i64 = x; y }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn add(a: i64, b: i64) -> i64 { return a + b } add(1, 2) }", TYPECHECK_OK);
    check_typecheck("{ fn add(a: i64) -> i64 { return a } add(1.5) }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn f(a: i64) -> i64 { return a } f(1, 2) }", TYPECHECK_WRONG_ARGUMENT_COUNT);
    check_typecheck("{ fn f() -> i64 { return 1.5 } f() }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn f() -> i64 { return 1 } let x: f64 = f(); x }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = to_i64(1.9); x }", TYPECHECK_OK);
    check_typecheck("{ let x: i32 = 5; x }", TYPECHECK_OK);
    check_typecheck("{ fn f(a: u8) -> i64 { return 1 } f(1) }", TYPECHECK_OK);
    check_typecheck("{ let x = 1.5; let y: i64 = x; y }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = 1; x = 2.5 }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = 1; x = 2; x }", TYPECHECK_OK);
    /* Boolean semantics. */
    check_typecheck("{ let b: bool = true; b }", TYPECHECK_OK);
    check_typecheck("{ let b: bool = 1 < 2; b }", TYPECHECK_OK);
    check_typecheck("{ fn f(b: bool) -> bool { return !b } f(true) }", TYPECHECK_OK);
    check_typecheck("{ fn f(b: bool) -> bool { return b && true } f(false) }", TYPECHECK_OK);
    check_typecheck("{ fn f(x: i64) -> i64 { if (x) { return 1 } return 0 } f(1) }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn f(x: i64) -> i64 { if (x < 2) { return 1 } return 0 } f(1) }", TYPECHECK_OK);
    check_typecheck("{ fn f() -> bool { return 1 } f() }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let b: bool = 1; b }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn f(b: bool) -> i64 { return b + 1 } f(true) }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn f(b: bool) -> i64 { if (b) { return 1 } return 0 } f(2) }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = 7 % 2; x }", TYPECHECK_OK);
    check_typecheck("{ let x: f64 = 7.5 % 2; x }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn main() -> i32 { return 0 } }", TYPECHECK_OK);
    check_typecheck("{ fn main(a: i64) -> i32 { return 0 } }", TYPECHECK_UNSUPPORTED_TYPE);
    check_typecheck("{ fn f() -> i32 { return 0 } f() }", TYPECHECK_OK);
    /* Pointers and arrays. */
    check_typecheck("{ let x: i64 = 42; let p: *i64 = &x; *p }", TYPECHECK_OK);
    check_typecheck("{ let x: i64 = 42; let p: *const i64 = &x; *p }", TYPECHECK_OK);
    check_typecheck("{ let x: i64 = 42; let p: *const i64 = &x; *p = 2 }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = 42; let p: *i64 = &x; let q: *const i64 = p; *q }", TYPECHECK_OK);
    check_typecheck("{ let x: i64 = 42; let p: *const i64 = &x; let q: *i64 = p; *q }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = 42; let p: *i64 = 5; *p }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = 42; let p: *i64 = &x; let y: i64 = p; y }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: f64 = 1.5; let p: *i64 = &x; *p }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = 42; *x }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = *&5; x }", TYPECHECK_INVALID_EXPRESSION);
    check_typecheck("{ let p: *i64 = null; p }", TYPECHECK_OK);
    check_typecheck("{ let x: i64 = null; x }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let a: [i64; 3] = [1, 2, 3]; a[1] }", TYPECHECK_OK);
    check_typecheck("{ let a: [i64; 3] = [1, 2]; a[1] }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let a: [i64; 2] = [1, 2.5]; a[1] }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let a: [i64; 0] = []; a }", TYPECHECK_UNSUPPORTED_TYPE);
    check_typecheck("{ let a: [i64; 2] = [1, 2]; a[1.5] }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let a: [i64; 2] = [1, 2]; a[true] }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let x: i64 = 5; x[0] }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn f(a: [i64; 2]) -> i64 { return a[0] } f([1, 2]) }", TYPECHECK_OK);
    check_typecheck("{ let x: i64 = 1; let p: *i64 = &x; p + 1 }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let a: [i64; 3] = [10, 20, 30]; let p: *i64 = &a[0]; p[2] }", TYPECHECK_OK);
    /* Structs, enums, unions. */
    check_typecheck("struct P { x: i64, y: i64 } fn main() -> i32 { let p: P = P { x: 1, y: 2 }; return to_i32(p.x); }", TYPECHECK_OK);
    check_typecheck("struct P { x: i64, x: i64 } fn main() -> i32 { return 0; }", TYPECHECK_INVALID_EXPRESSION);
    check_typecheck("struct P { x: i64, y: i64 } fn main() -> i32 { let p: P = P { x: 1 }; return 0; }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("struct P { x: i64, y: i64 } fn main() -> i32 { let p: P = P { x: 1, z: 2 }; return 0; }", TYPECHECK_UNDEFINED_VARIABLE);
    check_typecheck("struct P { x: i64, y: i64 } fn main() -> i32 { let p: P = P { x: 1, x: 2, y: 3 }; return 0; }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("struct P { x: i64 } fn main() -> i32 { let p: P = P { x: 1 }; return to_i32(p.z); }", TYPECHECK_UNDEFINED_VARIABLE);
    check_typecheck("struct Node { next: *Node, v: i64 } fn main() -> i32 { return 0; }", TYPECHECK_OK);
    check_typecheck("struct Bad { inner: Bad } fn main() -> i32 { return 0; }", TYPECHECK_UNSUPPORTED_TYPE);
    check_typecheck("enum Color: i32 { Red = 0, Green = 5, Blue } fn main() -> i32 { let c: Color = Color.Blue; return to_i32(c); }", TYPECHECK_OK);
    check_typecheck("enum Color: i32 { Red, Red } fn main() -> i32 { return 0; }", TYPECHECK_INVALID_EXPRESSION);
    check_typecheck("enum Color: f64 { Red } fn main() -> i32 { return 0; }", TYPECHECK_UNSUPPORTED_TYPE);
    check_typecheck("enum Color: i32 { Red } fn main() -> i32 { let x: i64 = Color.Red; return 0; }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("union Value { integer: i64, floating: f64 } fn main() -> i32 { let u: Value = Value { integer: 1 }; return to_i32(u.integer); }", TYPECHECK_OK);
    check_typecheck("union Value { integer: i64, floating: f64 } fn main() -> i32 { let u: Value = Value { integer: 1, floating: 2.5 }; return 0; }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("struct P { x: i64 } fn f(p: P) -> i32 { return 0; } fn main() -> i32 { return 0; }", TYPECHECK_OK);
    /* Legacy unannotated programs keep working unchanged. */
    check_typecheck("{ let x = 7 / 2; x }", TYPECHECK_OK);
    check_typecheck("{ fn f(a) { return a + 1 } f(2.5) }", TYPECHECK_OK);
    check_typecheck("{ y }", TYPECHECK_UNDEFINED_VARIABLE);
    check_typecheck("{ nosuch(1) }", TYPECHECK_UNDEFINED_FUNCTION);
}
static void test_typed_execution(void){
    check_three("{ let x: i64 = 7 / 2; to_f64(x) }", 3);
    check_three("{ let x = 7 / 2; x }", 3.5);
    /* Round 12: canonical loop reduction agrees in all layers. */
    check_three("{ let s: i64 = 7; let i: i64 = 1; let n: i64 = 10; while (i <= n) { s = s + i; i = i + 1 } to_f64(s) }", 62);
    check_three("{ let s: i64 = 0; let i: i64 = 0; let n: i64 = 10; while (i < n) { s = s + i; i = i + 1 } to_f64(s) }", 45);
    check_three("{ let s: i64 = 3; let i: i64 = 1; let n: i64 = 0; while (i <= n) { s = s + i; i = i + 1 } to_f64(s) }", 3);
    /* Round 8: exact integer literal boundaries in all layers. */
    check_three("{ let x: i64 = 9223372036854775807; if (x % 10 == 7) { 1 } else { 0 } }", 1);
    check_three("{ let x: i64 = -9223372036854775808; if (x % 10 == -8) { 1 } else { 0 } }", 1);
    check_three("{ let x: i64 = -9223372036854775807; if (x % 10 == -7) { 1 } else { 0 } }", 1);
    check_three("{ let x: i64 = 9223372036854775807; x + 1 }", -9223372036854775808.0);
    check_three("{ let x: i64 = 9223372036854775806; if (x % 10 == 6) { 1 } else { 0 } }", 1);
    check_three("{ fn add(a: i64, b: i64) -> i64 { return a + b } to_f64(add(40, 2)) }", 42);
    check_three("{ fn f(n: i64) -> i64 { if (n <= 1) { return 1 } return n * f(n - 1) } to_f64(f(6)) }", 720);
    check_three("{ let s: i64 = 0; let i: i64 = 1; while (i <= 10) { s = s + i; i = i + 1 } to_f64(s) }", 55);
    check_three("{ fn neg(x: i64) -> i64 { return -x } to_f64(neg(5)) }", -5);
    check_three("{ fn cmp(a: i64, b: i64) -> i64 { if (a < b) { return 1 } return 0 } to_f64(cmp(3, 4)) }", 1);
    check_three("{ let x: i64 = to_i64(2.9); to_f64(x) }", 2);
    check_three("{ let x: f64 = to_f64(3) + 0.5; x }", 3.5);
    check_three("{ fn is_even(n: i64) -> bool { return n % 2 == 0 } if (is_even(42)) { 1 } else { 0 } }", 1);
    check_three("{ fn is_even(n: i64) -> bool { return n % 2 == 0 } if is_even(41) { 1 } else { 0 } }", 0);
    check_three("{ let b: bool = true && false || true; if (b) { 7 } else { 9 } }", 7);
    check_three("{ let b: bool = !false; if (b) { 5 } else { 6 } }", 5);
    check_three("{ fn f(x: f64) -> bool { return x < 1.5 } if (f(1.25)) { 3 } else { 4 } }", 3);
    check_three("{ let b: bool = false && (1 / 0 == 0); if (b) { 1 } else { 2 } }", 2);
    check_three("{ let b: bool = true || (1 / 0 == 0); if (b) { 1 } else { 2 } }", 1);
    check_three("{ let x: i64 = 40; let p: *i64 = &x; *p = *p + 2; x }", 42);
    check_three("{ let x: i64 = 0; let p: *i64 = &x; let q: *i64 = &x; *p = 7; *q }", 7);
    check_three("{ fn inc(p: *i64) -> i64 { *p = *p + 1; return *p } let x: i64 = 41; inc(&x) + x }", 84);
    check_three("{ let x: i64 = 42; let p: *const i64 = &x; *p }", 42);
    check_three("{ let a: [i64; 4] = [10, 20, 30, 40]; a[1] = 99; a[0] + a[1] + a[2] + a[3] }", 179);
    check_three("{ let a: [i64; 5] = [1, 2, 3, 4, 5]; let s: i64 = 0; let i: i64 = 0; while (i < 5) { s = s + a[i]; i = i + 1 } s }", 15);
    check_three("{ let a: [i64; 3] = [10, 20, 30]; let p: *i64 = &a[0]; p[1] + p[2] }", 50);
    check_three("{ let a: [bool; 3] = [true, false, true]; if (a[0] && a[2]) { 1 } else { 0 } }", 1);
    check_three("{ let a: [f64; 2] = [1.5, 2.5]; a[0] + a[1] }", 4);
    check_three("{ let x: i64 = 5; let p: *i64 = &x; fn get() -> i64 { return *p } get() }", 5);
    check_three("{ let x: i64 = 1; fn set() -> i64 { let q: *i64 = &x; *q = 9; return x } set() + x }", 18);
    check_three("struct P { x: i64, y: i64 } { let p: P = P { x: 10, y: 20 }; p.x + p.y }", 30);
    check_three("struct Inner { v: i64 } struct Outer { inner: Inner, flag: bool } { let o: Outer = Outer { inner: Inner { v: 40 }, flag: true }; o.inner.v = o.inner.v + 2; if (o.flag && o.inner.v == 42) { 1 } else { 0 } }", 1);
    check_three("struct P { x: i64, y: i64 } { let p: P = P { x: 3, y: 4 }; let q: *P = &p; q.x = 30; p.x + q.y }", 34);
    check_three("struct P { x: i64, y: i64 } { let a: P = P { x: 1, y: 2 }; let b: P = a; b.x = 9; a.x + b.x }", 10);
    check_three("struct S { vals: [i64; 3] } { let s: S = S { vals: [5, 6, 7] }; s.vals[1] = 60; s.vals[0] + s.vals[1] + s.vals[2] }", 72);
    check_three("enum Color: i32 { Red = 0, Green = 5, Blue } { let c: Color = Color.Blue; if (c == Color.Blue) { to_f64(to_i64(c)) } else { 0 } }", 6);
    check_three("enum Color: i32 { Red = 0, Green = 5, Blue } { Color.Green }", 5);
    check_three("enum Shape: i32 { Circle(f64), Unit } { let s = Shape.Circle(42.0); match s { Shape.Circle(r) => r, Shape.Unit => 0.0 } }", 42);
    check_three("enum Shape: i32 { Circle(f64), Rect(f64, f64), Unit } { let s = Shape.Rect(10.0, 32.0); match s { Shape.Circle(r) => r, Shape.Rect(w, h) => w + h, Shape.Unit => 0.0 } }", 42);
    check_three("enum Shape: i32 { Circle(f64), Unit } { let s = Shape.Unit; match s { Shape.Circle(r) => r, Shape.Unit => 42.0 } }", 42);
    check_three("enum Shape: i32 { Circle(f64), Unit } { let s = Shape.Circle(1.0); match s { Shape.Circle(_) => 42.0, Shape.Unit => 0.0 } }", 42);
    check_three("enum Color: i32 { Red = 0, Green = 5, Blue } { let c = Color.Blue; match c { Color.Red => 0.0, Color.Green => 5.0, Color.Blue => 42.0 } }", 42);
    check_three("enum Shape: i32 { Circle(f64), Unit } { let s: Shape = Shape.Circle(2.0); match s { _ => 42.0 } }", 42);
    check_three("enum Shape: i32 { Circle(f64), Unit } struct Wrap { shape: Shape, tag: i64 } { let w: Wrap = Wrap { shape: Shape.Circle(42.0), tag: 7 }; match w.shape { Shape.Circle(r) => r, Shape.Unit => 0.0 } }", 42);
    check_three("enum Shape: i32 { Circle(f64), Unit } fn area(s: Shape) -> f64 { return match s { Shape.Circle(r) => r * r * 3.0, Shape.Unit => 0.0 }; } { area(Shape.Circle(2.0)) }", 12);
    check_three("enum Res: i32 { Ok(i64), Err(i64) } fn div2(a: i64) -> Res { if (a == 0) { return Res.Err(1); } return Res.Ok(84 / a); } fn compute(a: i64) -> Res { let v: i64 = div2(a)?; return Res.Ok(v + 1); } { match compute(2) { Res.Ok(v) => v, Res.Err(e) => e } }", 43);
    check_three("enum Res: i32 { Ok(i64), Err(i64) } fn div2(a: i64) -> Res { if (a == 0) { return Res.Err(1); } return Res.Ok(84 / a); } fn compute(a: i64) -> Res { let v: i64 = div2(a)?; return Res.Ok(v + 1); } { match compute(0) { Res.Ok(v) => v, Res.Err(e) => 40 + e } }", 41);
    check_typecheck("enum Res: i32 { Ok(i64), Err(i64) } { let v: i64 = Res.Ok(1)?; v }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("enum Res: i32 { Ok(i64), Err(i64) } fn f() -> i64 { let v: i64 = Res.Ok(1)?; return v; }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("enum Other: i32 { Ok(i64), Fail(i64) } fn f() -> Other { let v: i64 = Other.Ok(1)?; return Other.Ok(v); }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("enum Shape: i32 { Circle(f64), Unit } { let s = Shape.Circle(1.0); match s { Shape.Circle(r) => r } }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("enum Shape: i32 { Circle(f64), Unit } { let s = Shape.Circle(1.0, 2.0); 0 }", TYPECHECK_WRONG_ARGUMENT_COUNT);
    check_typecheck("enum Shape: i32 { Circle(f64), Unit } { let s = Shape.Circle(1.0); if (s == Shape.Unit) { 1 } else { 0 } }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("enum Shape: i32 { Circle(f64), Unit } { let s = Shape.Circle; 0 }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("enum Shape: i32 { Circle(f64), Unit } { match 42 { Shape.Circle(r) => r } }", TYPECHECK_TYPE_MISMATCH);
    check_three("union Value { integer: i64, floating: f64 } { let u: Value = Value { integer: 42 }; u.integer }", 42);
    check_three("struct Node { next: *Node, v: i64 } { let a: Node = Node { next: null, v: 1 }; let b: Node = Node { next: &a, v: 2 }; b.next.v + b.v }", 3);
    check_three("struct P { a: i32, b: i8, c: i64 } { sizeof(P) + alignof(P) + offsetof(P, c) }", 32);
    check_three("{ let s: *const char = \"hello\"; s[0] + s[4] }", 215);
    check_three("{ let s: *const char = \"hello\"; s[5] }", 0);
    check_three("{ let c: char = 'A'; to_i64(c) }", 65);
    check_three("{ let c: char = '\\xff'; to_i64(c) }", -1);
    check_three("{ let s: *const char = \"a\\0b\"; s[2] }", 98);
    check_three("{ let a: [char; 3] = ['x', 'y', 'z']; a[0] + a[1] + a[2] }", 363);
    check_three("fn second(s: *const char) -> char { return s[1]; } { second(\"hello\") }", 101);
    check_typecheck("{ let m: *char = \"hi\"; m }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let s: *const char = \"hi\"; *s = 'x'; 0 }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let s: *const char = \"hi\"; s[0] = 'x'; 0 }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ let c: char = 'a'; c + 1 }", TYPECHECK_OK);
    check_typecheck("{ let p: *char = null; let s: *const char = p; s }", TYPECHECK_OK);
    check_three("fn add(a: i64, b: i64) -> i64 { return a + b; } { let f = add; f(20, 22) }", 42);
    check_three("{ let t: i64 = 0; for (let i: i64 = 0; i < 5; i = i + 1) { t = t + i; } t }", 10);
    check_three("{ let t: i64 = 0; for (let i: i64 = 0; i < 10; i = i + 1) { if (i == 3) { continue; } if (i == 8) { break; } t = t + i; } t }", 25);
    check_three("{ let t: i64 = 0; let j: i64 = 0; while (j < 10) { j = j + 1; if (j == 2) { continue; } if (j == 5) { break; } t = t + 1; } t }", 3);
    check_three("{ let t: i64 = 0; for (let i: i64 = 0; i < 3; i = i + 1) { for (let j: i64 = 0; j < 3; j = j + 1) { if (j == 1) { break; } t = t + 1; } } t }", 3);
    check_three("{ let n: i64 = 0; for (;;) { n = n + 1; if (n == 4) { break; } } n }", 4);
    check_typecheck("{ break; }", TYPECHECK_INVALID_EXPRESSION);
    check_typecheck("{ continue; }", TYPECHECK_INVALID_EXPRESSION);
    check_typecheck("fn f() -> i64 { while (true) { fn g() -> i64 { break; } } return 0; }", TYPECHECK_INVALID_EXPRESSION);
    check_three("{ let b: *u8 = alloc(4); b[0] = 65; b[1] = 66; to_i64(b[0]) + to_i64(b[1]) }", 131);
    check_three("struct Box { data: *i64, len: i64 } { let b: Box = Box { data: alloc(16), len: 0 }; b.data[0] = 42; b.data[0] }", 42);
    check_three("struct P { x: i64, y: i64 } { let p: *P = alloc(16); p.x = 20; p.y = 22; free(p); p.x + p.y }", 42);
    check_three("{ let b: *u8 = alloc(0); if (b == null) { 42 } else { 0 } }", 42);
    check_three("{ free(null); 42 }", 42);
    check_typecheck("{ let p: *i64 = alloc(8); free(p); p }", TYPECHECK_OK);
    check_typecheck("{ alloc(1.5) }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ free(42) }", TYPECHECK_TYPE_MISMATCH);
    check_three("fn add(a: i64, b: i64) -> i64 { return a + b; } fn mul(a: i64, b: i64) -> i64 { return a * b; } fn pick(w: i64) -> fn(i64, i64) -> i64 { if (w == 1) { return add; } return mul; } { let p = pick(1); p(20, 22) }", 42);
    check_three("fn add(a: i64, b: i64) -> i64 { return a + b; } fn apply(f: fn(i64, i64) -> i64, x: i64, y: i64) -> i64 { return f(x, y); } { apply(add, 20, 22) }", 42);
    check_three("fn add(a: i64, b: i64) -> i64 { return a + b; } { let f: fn(i64, i64) -> i64 = add; if (f == null) { 0 } else { f(20, 22) } }", 42);
    check_three("fn add(a: i64, b: i64) -> i64 { return a + b; } { let f = add; f = null; if (f == null) { 42 } else { 0 } }", 42);
    check_three("fn add(a: i64, b: i64) -> i64 { return a + b; } fn twice(f: fn(i64, i64) -> i64) -> fn(i64, i64) -> i64 { return f; } { let p = twice(add); p(20, 22) }", 42);
    check_typecheck("fn add(a: i64, b: i64) -> i64 { return a + b; } fn main() -> i32 { let f: fn(i64) -> i64 = add; return 0; }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("fn add(a: i64, b: i64) -> i64 { return a + b; } fn apply(f: fn(f64, f64) -> f64) -> i64 { return 0; } fn main() -> i32 { return to_i32(apply(add)); }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("fn add(a: i64, b: i64) -> i64 { return a + b; } { let f = add; f(1) }", TYPECHECK_WRONG_ARGUMENT_COUNT);
    check_typecheck("fn add(a: i64, b: i64) -> i64 { return a + b; } { let f = add; f(1.5, 2.5) }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("fn add(a: i64, b: i64) -> i64 { return a + b; } { let f = add; f + 1 }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("{ fn outer() -> i64 { fn inner(a: i64) -> i64 { return a; } let f = inner; return f(1); } outer() }", TYPECHECK_UNSUPPORTED_TYPE);
    check_typecheck("fn add(a: i64, b: i64) -> i64 { return a + b; } { let p: *i64 = add; p }", TYPECHECK_TYPE_MISMATCH);
    check_typecheck("fn add(a: i64, b: i64) -> i64 { return a + b; } { let f: fn(i64, i64) -> i64 = null; if (f == null) { 42 } else { 0 } }", TYPECHECK_OK);
    check_three("struct P { x: i64, y: i64 } { fn getx(p: P) -> i64 { return p.x; } let p: P = P { x: 42, y: 1 }; getx(p) }", 42);
    check_three("struct P { x: i64, y: i64 } { fn make(a: i64) -> P { return P { x: a, y: 2 }; } let p: P = make(40); p.x + p.y }", 42);
    check_three("struct P { x: i64, y: i64 } { fn bump(p: P) -> P { return P { x: p.x + 1, y: p.y }; } let p: P = P { x: 41, y: 0 }; let q: P = bump(p); if (p.x == 41) { q.x } else { 0 } }", 42);
    check_three("{ fn f(a: [i64; 2]) -> i64 { return a[0] + a[1] } f([40, 2]) }", 42);
    check_three("struct P { x: i64 } { let p: P = P { x: 42 }; let q: *i64 = &p.x; *q }", 42);
}
int main(void){
    test_type_names();
    test_typechecking();
    test_typed_execution();
    puts("typed tests passed");
    return 0;
}
