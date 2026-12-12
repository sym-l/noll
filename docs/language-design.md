<!--
  Copyright (c) 2026, Voctl
  SPDX-License-Identifier: BSD-2-Clause
-->
# NOLL language design

This document defines what NOLL is, what programs mean, and how the
compiler is organized. It describes the language in two layers that
must not be confused. The first layer is implemented today and is
what the test suite exercises: a statically checked subset with
`i64` and `f64` annotations on top of the original untyped language,
native compilation through the existing IR/MIR/x86-64 pipeline, and
the differential interpreters. The second layer is the design
target for the transformation into a general-purpose systems
language. Where a feature belongs to the second layer only, the text
says so explicitly. Nothing in the second layer should be read as a
claim about current behavior.

## Identity

NOLL is a small, statically typed, ahead-of-time compiled language
that generates native x86-64 machine code directly, through its own
intermediate representations and its own ELF64 object writer. The
system linker is used only to link objects; no external compiler
ever sees NOLL source or NOLL intermediate code. The language is
procedural and imperative. It has no garbage collector, no hidden
heap allocation, and no exception mechanism. A NOLL program's memory
behavior is visible in its source: values live on the stack unless
the program asks for heap storage through the allocation interface.

The design philosophy is "small by design, native by nature". Every
feature pays for its complexity with a concrete systems-programming
use. The language is deliberately not a copy of C, Rust, Zig, or Go.
Where NOLL borrows a familiar shape — `fn` declarations, `let`
bindings, brace-delimited blocks — the semantics are defined here,
independently of any other language's accidental behavior.

The target platform for this work is x86-64 Linux with the System V
AMD64 ABI and ELF64 objects. Target-specific concerns are isolated
in the backend; the frontend and the typed intermediate
representations contain no x86-64 concepts.

## Programs and compilation

A NOLL source file contains declarations. A declaration is a
function definition, a struct or enum type definition, an `extern`
declaration, or a module item in the eventual module system
described in `docs/modules.md`. Compiling a program produces either
an executable (with the system linker performing the final link
against the NOLL runtime archive and libc) or a relocatable ELF64
object when `-c` is given. Separate compilation is a design goal:
each translation unit is compiled independently against the
declarations it imports, and linking resolves what remains.

A program is a sequence of top-level declarations. Its entry
point, when it has one, is a function named `main` with the
signature `fn main() -> i32` and no parameters: the generated
executable's process entry calls it through a small C shim and
returns its `i32` result as the process exit status (the operating
system keeps the low eight bits, so return values outside
`0..255` wrap modulo 256 and negative values appear as their
two's-complement low byte, exactly as for a C `main`). A program
without a typed `main` keeps the legacy form: a single block
expression whose value the driver prints. The two forms are
distinguished by the compiler — presence of a top-level
`fn main() -> i32` selects the typed entry, and the synthetic
legacy root function is renamed out of the entry symbol's way —
and the transition rules below state exactly how they interact
during the migration.

## Types

The built-in types are `void`, `bool`, `char`, the signed integers
`i8`, `i16`, `i32` and `i64`, the unsigned integers `u8`, `u16`,
`u32` and `u64`, and the floating-point types `f32` and `f64`. All
of them are recognized by the lexer, the parser, and the type
checker today. Only `i64` and `f64` are lowered by the native
backend in the current increment; annotating a variable, parameter,
or return value with another built-in type is a compile-time error
that names the type and the limitation, never a silent
approximation. The full rules — promotions, conversions, overflow,
comparison semantics — are defined in `docs/type-system.md` and
implemented by the type checker in `src/typecheck.c`.

Three rules are worth stating here because everything else follows
from them. First, there are no implicit conversions between
unrelated types: an `f64` value is never silently an `i64`, and
mixing signed and unsigned operands in one arithmetic expression is
an error. Second, integer literals adapt to a numeric context
(they are compatible with both `i64` and `f64` expectations), while
floating-point literals only fit floating-point contexts. Third,
conversions are written out. In the current increment they are the
`to_i64` and `to_f64` builtins; a cast syntax is planned once the
type system itself is stable, and the builtins will remain as
ordinary library functions or be removed in favor of casts — the
migration document records which.

Pointers (`*T`, `*const T`) and fixed-size arrays (`[T; N]`) are
implemented now, with the semantics in the type-system and
memory-model documents: address-of and dereference, checked
mutability (mutable may flow into const, never back), a `null`
literal, unchecked indexing, and no pointer-arithmetic syntax
beyond the internal computation indexing performs. Arrays are
not passed or returned by value yet. User-defined types are
structs, enums, and unions with explicit layout rules, plus
function types. Their
representations are C-compatible when declared through the
interoperability interface (see `docs/c-interop.md`); for noll-only
declarations the layout is fixed by `docs/memory-model.md` and is
the same stable rule, so that a struct's layout never depends on
who declared it. Aggregates are passed and returned according to
the System V classification rules for aggregates, which the backend
implements together with the struct layout code; until that
increment ships, aggregates are a design commitment, not a
supported feature, and the compiler rejects them rather than
lowering them incorrectly.

Strings are immutable byte sequences. A string literal
(`"hello"`) denotes NUL-terminated bytes in static read-only
storage and has type `*const char`; there is no mutable string
type and no concatenation. Character literals (`'a'`) have type
`char`, a signed one-byte integer (on this target, exactly C's
`char`). The full rules — escapes, embedded NULs, UTF-8 source
bytes, and how `char` storage differs between pointer access
(byte-exact, C-compatible) and ordinary variables/arrays
(word-normalized like every other narrow integer). Heap storage
is explicit through the `alloc`/`free` builtins returning the
raw `*u8` pointer type; there is no garbage collector and no
hidden allocation anywhere in the language — are in the
type-system and memory-model documents.

## Functions and control flow

Functions are declared with `fn`, a name, typed parameters, and an
optional return-type arrow. A function body is a block of
statements. `return expr;` exits the function with a value whose
type must match the declared return type; a bare `return;` is legal
only in a function with no return annotation today and, in the
target language, in a `void` function. Recursion is unrestricted.
Functions may be nested lexically, and a nested function may refer
to variables of its enclosing functions; those references are
captures resolved through the lexical chain at compile time.

The current implementation realizes captures with a static link
register, in the classic style: calling a nested function passes a
pointer to the defining activation, and captured accesses walk the
chain. Captures do not escape — a nested function that captures
variables is not a value and cannot be stored — so a capture is
valid exactly as long as the defining activation is alive, which
is precisely the call's lifetime. This is a deliberate, small
semantics. Whether nested functions survive into the final
language is an open design question recorded in the roadmap;
first-class closures with heap allocation are explicitly out of
scope.

Function pointers are the language's indirect-call mechanism: a
flat code address plus an explicit signature type
(`fn(i64, i64) -> i64`), with no environment attached. A top-level
(or block-level) function name used as a value denotes its
address; it can be stored, assigned, passed, returned, compared
against `null` and other pointers of the same signature, and
called indirectly. Nested functions are not values (they may
capture), and there is no `&` form for taking a function address —
the name itself is the value. Calling through `null` is undefined
behavior, exactly like dereferencing a null data pointer. At
`extern "C"` boundaries the signature carries the C convention,
and a scalar-signature NOLL function may be passed to C (the
conventions coincide for scalars); aggregate signatures must
match their convention exactly.

Enums may carry payloads (`enum Shape { Circle(f64), Unit }`),
making them tagged objects consumed with `match`: patterns name
a variant and bind its payloads to fresh variables, a wildcard
arm covers the rest, and the checker requires exhaustiveness.
Equality and integer conversion are not defined on payload
enums — match on them instead. Payload-free enums keep the
plain discriminant representation and all existing operations.
A tagged enum with one-payload `Ok`/`Err` variants doubles as a
result type: `expr?` unwraps `Ok` or returns `Err` from the
enclosing function (see the type-system document).

Control flow consists of `if` with an optional `else` (including
`else if` chains), `while`, `for`, `break`, `continue`, and
`return`. A `for` loop is `for (init; condition; step) block`
where each clause may be empty (an empty condition is true); the
initializer may be a `let` scoped to the loop, an assignment, or
an expression statement, and the step runs after every
iteration, including after `continue`. `break` and `continue`
apply to the innermost enclosing loop and are errors outside
one (a nested function resets the loop context). Loops share
the iteration budget described below. Blocks introduce scopes.
`let` declares a variable in the current scope; assignment
(`x = expr;`) resolves to the nearest enclosing binding and is an
error if none exists. Shadowing in an inner block is legal and
does not affect the outer binding. Variable declarations are not
hoisted: a name is visible only after its declaration, except that
function names are visible throughout their containing block, which
is what makes mutual recursion work.

Comparisons produce `bool`, and in a typed (annotated) function
the condition of an `if` or `while` must have type `bool`;
`true`/`false` literals, boolean variables, parameters, and return
values are all genuine `bool`s, stored as a normalized 0 or 1 in a
general-purpose register or word slot (see the type-system
document). Parentheses around a condition are optional.
Short-circuit `&&`/`||` semantics are exactly the branch lowering:
the right operand of `&&` is evaluated only when the left is true,
and of `||` only when the left is false. In legacy (unannotated)
functions, conditions may still be numeric and boolean values
still convert to the numbers `0.0`/`1.0` at legacy boundaries;
the migration document spells out that interoperation so that no
program's meaning depends on which layer you read.

## Memory model

NOLL has no garbage collector and performs no hidden allocation.
Local variables and aggregates declared in a function live in that
function's stack frame. Heap storage is obtained explicitly through
the allocation interface of the standard library (a thin layer over
the C allocator exposed from the runtime library), and released
explicitly. Ownership is by convention: the programmer who obtains
a pointer is responsible for releasing it, and the compiler does
not track or enforce that responsibility. There is deliberately no
borrow checker.

Pointers are typed (`*T`, `*const T` in extern declarations).
Dereferencing a null pointer, calling through a null function
pointer, misaligned access through a cast pointer, and reading
uninitialized memory are all outside the defined semantics; the
compiler is not required to diagnose them, and the native backend
will fault exactly as the generated instructions dictate. The
language avoids undefined behavior wherever a cheap, predictable
rule exists — integer overflow wraps, division by zero is a
runtime error in the interpreters and a hardware trap in native
code — and the memory-model document states each rule precisely,
including array indexing (in-bounds by contract; out-of-bounds
access is the programmer's responsibility and is not checked) and
struct layout (fields in declaration order, padded to each field's
alignment, struct alignment the maximum field alignment).

## Errors

Compile-time diagnostics carry a stage name, a message that names
the types or identifiers involved, and a line and column, followed
by the offending source line with a caret. The driver runs the same
pipeline as the test suite — parse, name resolution, type checking,
IR lowering and validation, optimization, MIR lowering and
validation, allocation, selection, frame layout, ABI lowering,
emission, ELF writing, linking — and the diagnostic names the stage
that failed. Runtime behavior is part of the language definition,
not an accident of the backend: the interpreters and the native
backend agree on every case the language defines, and the known
divergences (IEEE results in native code where interpreters report
errors, hardware traps for integer division by zero) are enumerated
in the type-system document and pinned by differential tests.

There is no exception mechanism and none is planned. Fallible
operations return status values or sentinel results defined by the
standard library, following the C tradition NOLL interoperates with.

## Standard library and runtime

The runtime library is a small C archive (`runtime/noll_runtime.c`)
that provides the math wrappers, the `print`/`input` primitives,
and eventually the allocation and I/O entry points the standard
library is built on. The standard library proper is written in NOLL
and organized into modules — `std.io`, `std.string`, `std.memory`,
`std.file`, `std.fs`, `std.process`, `std.time`, `std.math`,
`std.net` — built incrementally in that priority order. Console
output and input exist today as the `print` and `input` builtins,
whose redesign into the typed library is recorded in the roadmap;
in the target language they are ordinary functions with defined
types, not compiler magic, and the current builtins are the
transition's placeholder for them. The compiler itself never
allocates on the user's behalf.

## Modules

A program is built from one or more files: `import "path";` at
top level splices the named file's statements into the importing
program (paths resolve relative to the importing file, then to
the working directory). Import cycles are parse errors. There
is no namespace or visibility system in this increment — all
top-level names share one scope, so library authors prefix their
names (`arena_new`, `str_len`). The shipped standard library
lives in `std/` (`std.memory` arena allocation, `std.string`
byte-string helpers) and is written in NOLL itself, importing it
is the intended way to reuse it. Separate compilation with
`-c` produces objects that link with other NOLL objects and C
objects through the system linker.

## Interoperability

C interoperability is a first-class goal, specified in
`docs/c-interop.md`. NOLL declares external functions with
`extern "C" fn name(...) -> T;`, calls C functions through the
System V classification it already implements, and exports NOLL
functions with C-compatible names and layouts. Primitive types map
to their C counterparts of the same size and signedness (`i32` is
`int32_t`'s bit pattern, passed in a general-purpose register;
`f64` is `double`, passed in an XMM register). The same program can
call `puts` from libc through an `extern "C"` declaration today;
the runtime wrappers are the other C surface, for the math
builtins and allocation.

## Modules

The module system is designed in `docs/modules.md`: named modules,
explicit imports, visibility by declaration, one translation unit
per file, object files via `-c`, and no package manager in the
first version. The current compiler implements file imports
(splicing with cycle detection, no namespaces yet); the module
increment adds namespaces and visibility once the type system
they must name is stable — pointers and aggregates have landed,
so that sequencing constraint is satisfied.

## What is not planned

NOLL will not have classes, inheritance, interfaces, generics,
garbage collection, exceptions, operator overloading, or macros.
Each of those buys abstraction at the price of the predictability
the language exists to provide. If a future increment needs one of
them, this document must be amended with a justification before any
code is written, following the rule that no feature is implemented
whose semantics have not been designed here first.
