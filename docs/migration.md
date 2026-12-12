<!--
  Copyright (c) 2026, Voctl
  SPDX-License-Identifier: BSD-2-Clause
-->
# Migrating from NOLL 1.0 to the typed language

NOLL 1.0 is a mathematical language with one numeric type. The
transformed language is a statically typed systems language, and
the two are not source-compatible in general. This document is the
complete list of what changes, what keeps working during the
transition, and what is removed when. It is written for someone
with a working 1.0 program who wants to know what to do with it.
Most of the transformation has landed: the full scalar type
set, `bool`, pointers and arrays, aggregates with C-compatible
layout and ABI passing, function pointers, `char` and string
literals, heap allocation, file imports with a small standard
library, dynamic collections, enum payloads with `match`, and
the `Result`/`?` convention. This document records what
changed for existing programs and what remains open.

## What keeps working, unchanged

Every valid 1.0 program that does not use the features listed
below compiles and behaves exactly as it did, including its
result. The examples in `examples/` are the regression set for
this claim, and the full test suite and the differential tests run
them through every layer. Concretely, unannotated variables and
parameters are `f64`, comparisons produce the numeric values
`1.0`/`0.0`, blocks evaluate to their last statement's value,
functions return their body's block value when they do not return
explicitly, and the program result is printed by the driver shim.
Math builtins, `print(x)` returning its argument, `input()`,
captures, recursion, and the symbolic `simplify`/`diff` REPL forms
all keep their 1.0 meanings. The checker enforces the new rules
only where an annotation (or a call to an annotated function)
creates a typed boundary; legacy code that never crosses one is
checked under the legacy rules and accepted exactly as before.

## What changes now

Annotations are new syntax, so no 1.0 program can contain them,
but they change the meaning of programs that use them in three
ways worth knowing before writing any. An annotated `i64` variable
holds a true 64-bit integer: `7 / 2` assigned to an `i64` is `3`,
where the same text assigned to an unannotated variable is `3.5`.
Values do not convert implicitly across the `i64`/`f64` boundary —
passing an `f64` variable to an `i64` parameter, or returning an
`f64` from an `i64` function, is a compile-time type error with a
located diagnostic — so crossing the boundary is written
`to_i64(x)` or `to_f64(x)`. And integer overflow wraps rather than
promoting to a double: a loop counting in `i64` wraps at the width
of the type, while the same loop unannotated counts in doubles and
stops being exact past 2^53. These are the semantics the
interpreter, the MIR interpreter, and the native backend all
implement for annotated code, and `tests/test_typed.c` pins them.

One boundary is worth spelling out because it surprises everyone:
an integer *literal* is adaptable to both types, so `add(40, 2)`
calls an `i64` function fine, and `1.5 + 2` promotes the literal.
But a variable is not a literal. `let x: i64 = 40; f64_fn(x)` is an
error, and the fix is `f64_fn(to_f64(x))`, not a literal rewrite.

## What changed, and what remains

Landed since the 1.0 baseline, in order: the type checker and
integer widths; genuine `bool` (comparison results are `bool`
everywhere, with legacy contexts reading them as `1.0`/`0.0`, so
no 1.0 program changes meaning); the typed entry point
`fn main() -> i32` alongside the legacy program form (a program
with a top-level typed `main` exits with its return value
instead of printing its result — wrap the computation in `main`
and return `to_i32(...)` of the result, or print it yourself);
pointers and arrays; structs/unions/enums with C layout;
System V aggregate passing to C; function pointers; `char` and
string literals; `alloc`/`free`; imports and `std/`; `for`
loops with `break`/`continue`; payload enums with `match`; and
integer `a.b` field access keeps working unchanged throughout.

Still open, by design decision rather than omission: nested
functions and captures keep their static-link semantics (they
coexist with function pointers; `examples/captures.noll` remains
valid and unchanged), and conversions stay spelled `to_i64`/
`to_f64`/`to_char`/etc. rather than a cast operator — see the
roadmap's deferred decisions.

## Keeping the mathematics

The numerical and symbolic features that defined NOLL 1.0 do not
disappear; they move. `sin`, `cos`, `sqrt`, `pow`, and the other
math builtins become ordinary `std.math` functions over `f64`
(and `f32` when lowered), callable through the same extern/runtime
mechanism everything else uses, with the same IEEE behavior.
Symbolic simplification and differentiation stay where they belong
by nature: in the REPL and in tooling built on the AST, as
compile-time/source-transformation facilities, not as runtime
operations a systems program performs on its own code. A 1.0
program that differentiates an expression in the REPL keeps doing
exactly that. A program that relied on the evaluator's
double-everywhere arithmetic for exact integer work should move
that work to `i64` annotations, which is both faster and exact
past the double53 boundary.
