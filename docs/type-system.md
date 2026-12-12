<!--
  Copyright (c) 2026, Voctl
  SPDX-License-Identifier: BSD-2-Clause
-->
# NOLL type system

This document defines the static type system: the built-in types,
the typing rules the checker enforces, and the runtime arithmetic
semantics that both the interpreters and the native backend
implement. It describes the target rules and, where the current
increment is narrower, says exactly where the boundary is. The
checker is `src/typecheck.c`; the type definitions are in
`include/noll_types.h`.

## Built-in types

The language has one void type, one boolean type, a character type,
four signed integer widths (`i8`, `i16`, `i32`, `i64`), four unsigned
widths (`u8`, `u16`, `u32`, `u64`), and two floating-point widths
(`f32`, `f64`). Sizes and alignments are the natural ones: a type's
size equals its width in bytes (with `bool` and `char` occupying one
byte), and its alignment equals its size. `void` has size zero and
appears only as a return type. These are C-compatible shapes:
`i32` has the size and register classification of a C `int32_t`,
which is what lets a NOLL function and a C function call each other
through the System V AMD64 ABI without conversion shims.

In the current increment `i64`, `f64`, and `bool` annotations are
lowered, as are pointers to those scalar types and fixed-size
arrays of them; `i32` is lowered in exactly one place: as the
return type of a top-level `fn main() -> i32`, where the value is
truncated to 32 bits at the process boundary (see below). Every
supported scalar — `i64`, `f64`, `bool`, and every pointer —
occupies one machine word (8 bytes, 8-byte aligned) in registers,
slots, and array elements alike. That uniformity is deliberate:
it keeps the layout rule for this increment to one sentence, and
the narrower C types (`i32` storage, `_Bool` fields) arrive with
the aggregate work, where C layout compatibility actually bites. Every other built-in type name is accepted by the parser
and understood by the type checker, and then rejected with a
diagnostic that names the type and states the limitation. Widening
the lowered set is a backend increment (each width needs its
sign-extension and truncation rules in selection), not a checker
change, because the checker already implements the target rules
for the widths it currently rejects at the lowering boundary; the
rejection happens in the checker so that no program can reach
lowering with semantics the backend does not implement.

## Annotations and inference

A variable declaration may carry a type annotation: `let x: i64 = 5;`.
Without an annotation, the declared type is inferred from the
initializer, with one deliberate legacy rule: an unannotated
declaration in a legacy (unannotated) context has type `f64`,
because that is what the original language evaluated to. Inference
is therefore local and predictable — it never looks past the
initializer — and once NOLL programs are written in the annotated
style, inference is simply "the type of the initializer expression"
with the literal rules below.

Function parameters follow the same rule: an annotated parameter
has the annotated type, an unannotated parameter has type `f64` in
the legacy style. A function with a return annotation must return
values of that type on every `return` path and, if its body is a
block whose last statement is an expression, that value must also
have the return type. A bare `return;` is legal only when the
function has no return annotation (the eventual `void` case).

## Literals

An integer literal (decimal digits, no point, no exponent) has the
type `i64` for checking purposes, but it is *adaptable*: it is
compatible with an `i64` expectation and with an `f64` expectation.
A floating-point literal (with a point or an exponent) has type
`f64` and is compatible only with `f64`. An expression built
entirely from integer literals and integer operators keeps the
literal adaptability, so `abs(0 - 5)` is usable where an `f64` is
expected, while a variable of type `i64` is not adaptable to `f64`
at all. This is the one implicit conversion in the language, and
it exists so that integer literals do not need a suffix in the
common case. There are no literal suffixes in the current syntax;
if widths below `i64` are lowered later, the literal typing rule
will be revisited in this document before it changes in code.

Integer literals that do not fit in `i64` are a compile-time error
in an integer context. In a floating context the same lexeme is
read as a C double, which is the legacy behavior; the checker
accepts it because the literal is adaptable, and the value is the
nearest double. No octal or hexadecimal literal syntax exists yet.

## Operators

Arithmetic operators (`+`, `-`, `*`, `/`) require both operands to
have the same type, with the literal rule above as the only
adaptation. The result has the operand type. Mixing `i64` with
`f64`, signed with unsigned, or different widths is a type error.
Exponentiation (`^`) is a floating-point operation: both operands
must be `f64`-compatible (an integer literal is acceptable, an
`i64` variable is not), and the result is `f64`.

Comparison operators (`==`, `!=`, `<`, `<=`, `>`, `>=`) apply to two
operands of the same type (again with literal adaptation) and
produce `bool` in every context — there is no mode in which a
comparison yields an integer or a float. What differs between
contexts is only how a `bool` value may be *used*: in a typed
function it can be stored in a `bool` variable, passed to a `bool`
parameter, returned from a `bool` function, negated, combined
with `&&`/`||`, used as a condition, or compared with `==`/`!=`
against another `bool`, and nothing else. In a legacy function,
a `bool` value additionally converts to the legacy numbers
`1.0`/`0.0` at arithmetic boundaries, conditions, and unannotated
assignments, which is what keeps 1.0 programs observing exactly
the values they always observed. Conditions in `if`, `else if`,
and `while` must have type `bool` inside a typed function; a
numeric condition there is a type error naming both types.

Integer comparisons are signed for signed types and unsigned for
unsigned types. The current backend implements the signed rules
for `i64`; unsigned comparisons of `u64` values will use the
unsigned condition codes when that width is lowered, and the
checker already refuses to mix signedness so no program can depend
on the wrong interpretation in the meantime.

Logical `&&` and `||` short-circuit and produce `bool`; `!` is
logical negation and produces `bool`. In a typed function their
operands must be `bool`; in a legacy function any numeric operand
is accepted and read as false-when-zero, as before. Unary `-`
preserves the operand type (integer negation wraps); unary `+` is
a no-op. The `%` operator is integer modulo: both operands must
have the same integer type (in practice `i64`, or integer
literals), the result has that type, and it is the remainder of
truncating division, so `a == (a / b) * b + a % b` holds for every
`b != 0`, including negative operands — the sign of the result is
the sign of the dividend. Floating-point operands to `%` are a
type error. Division by zero (for both `/` and `%`) is a runtime
error in the interpreters and a hardware trap in native code.

## Overflow, division, and floating point

Integer overflow wraps. Addition, subtraction, and multiplication
are computed modulo 2^width, which is two's-complement wrap for
signed types; the native backend gets this for free from the
hardware instructions, and the interpreters implement it with
unsigned arithmetic internally so that no signed-overflow undefined
behavior exists in the compiler's own C code. Integer division
truncates toward zero. Division by zero is defined behavior, not
undefined behavior: the interpreters report a runtime error, and
native code executes the dividing instruction, which traps; both
outcomes are part of the language definition, and the known
divergence between them is pinned by tests rather than hidden.
The single overflowing division, the most negative value divided
by −1, follows the same rule (error in interpreters, trap natively)
because the hardware cannot produce a result for it.

Floating-point arithmetic is IEEE 754 binary64 for `f64` (and
binary32 for `f32` when lowered). Three divergences between the
interpreters and native code are part of the definition and are
tested, not accidental: the interpreters reject non-finite results
and domain errors (such as square root of a negative number) as
runtime errors, while native code propagates the IEEE result
(infinity, NaN). Signed zero is observable in both: negating `0.0`
produces `-0.0`, and the simplification passes are forbidden from
rewriting expressions in ways that would erase that distinction.
`f32` values are stored in eight-byte slots during the transition
and rounded to binary32 at every operation that defines one, when
that width is lowered; until then `f32` annotations are rejected.

## Conversions

There are no implicit conversions between `i64` and `f64` values.
The current syntax for conversion is two builtins: `to_i64(x)`
truncates its argument toward zero (for a floating argument), or is
the identity (for an integer argument), and yields `i64`; `to_f64(x)`
yields the floating value of an integer argument, or is the
identity for a floating argument. Both are lowered to explicit
convert instructions in MIR (`FTOI`/`ITOF`), never to a silent
reinterpretation, and both are available in every interpreter.
A cast syntax (`x as i64`) is the planned long-term spelling; the
builtins remain correct in the meantime and their semantics will
not change under cast syntax, which is why the type checker treats
them as ordinary checked builtins rather than parser magic. There
is also `to_i32(x)`, which truncates its argument to the low 32
bits and sign-extends, yielding an `i32` value; it exists for the
`main` return type below, and an `i32` value widens to `i64`
losslessly wherever an `i64` is expected. Outside a `main`
signature, `i32` annotations are rejected like the other
not-yet-lowered widths.

## The `main` signature and exit status

A program's entry point is `fn main() -> i32`: no parameters, a
32-bit integer result. The generated executable's C-runtime entry
calls it (through a three-line generated shim that declares it as
an ordinary C `int` function, so the truncation to 32 bits happens
by the ordinary ABI rule for `int` returns) and returns its value
from C `main`; the operating system then keeps the low eight bits
as the process exit status. Returning `300` therefore exits with
status 44, and returning `-1` with status 255 — the documented
platform policy, identical to a C program returning the same
values. An integer literal is compatible with the `i32` return
type, as is any `i64` expression passed through `to_i32(...)`.

Conversion of a floating value that does not fit in `i64` follows
the hardware conversion instruction in native code and truncation
in the interpreters; values outside the `i64` range are therefore
not portable results and must not be relied on. NaN converts to
the platform's indefinite integer value natively and to 0 in the
interpreters; again, a defined divergence, pinned by tests when
the relevant cases are added.

## Pointers and arrays

A pointer type `*T` (mutable pointee) or `*const T` (read-only
pointee) carries its scalar pointee type `T`. Three rules govern
them. Mutability flows one way: a `*T` value is compatible where a
`*const T` is expected, never the reverse, and writing through a
`*const T` (a dereference assignment or an indexed store through
it) is a type error. The pointee type must match exactly — there
is no conversion between `*i64` and `*f64`, and none between a
pointer and an integer in either direction; the explicit
conversions below do not include pointer conversions. The `null`
literal has the null type, compatible with every pointer type and
with nothing else; it is represented by the all-zero machine word.

`&e` requires `e` to be addressable: a variable, an array element
`a[i]`, or a dereference `*p` (whose address is `p` itself). The
address of anything else — a literal, a call result, an arithmetic
expression — is rejected with the diagnostic "invalid expression"
at the `&`. `*p` requires `p` to have a pointer type (dereferencing
anything else is a type mismatch naming the expected pointer type)
and yields the pointee type. Indexing `e[i]` requires `e` to be an
array or a pointer and `i` to be an integer (an integer literal or
an `i64` value; a floating or boolean index is a type error), and
yields the element/pointee type. Writing through a pointer
element of a `*const T` is rejected exactly like a dereference
assignment.

An array type `[T; N]` requires a compile-time length `N > 0`
(a zero length is rejected as an unsupported type) and a supported
scalar element type. Arrays are values only in storage: they can
be declared, initialized, indexed, assigned element-wise or
wholesale, addressed, and (since the aggregate increment) passed
and returned by value; they cannot be captured by a nested
function (the checker rejects capture with an unsupported-type
diagnostic), and using an array variable as a value in arithmetic
or a comparison is a type error — there is no decay, so a call
argument always names the whole array.
Pointer-to-pointer and array-of-pointer types are likewise
rejected in this increment. Pointer equality (`==`/`!=`) between
pointers of the same pointee type, and against `null`, is defined
and produces `bool`; ordering pointers and doing arithmetic on
them is a type error (indexing is the one sanctioned computation,
defined in the memory-model document).

## Aggregates

Structs, unions, and enums are nominal types: two aggregates
with identical fields are different types, and a value is
assignable only to its own nominal type (plus the explicitly
permitted conversions: an enum converts to and from its
underlying integer type with the `to_*` builtins or a
`Type(expr)` call, and nothing converts implicitly in either
direction). Struct and union values can be declared,
initialized field by field, copied by whole-value assignment,
and passed and returned by value. Internal calls use a
pointer-based convention (see the memory-model document); at
`extern "C"` boundaries the System V eightbyte classification
applies, with whole-aggregate rollback to the stack when the
registers run out and MEMORY-class results returned through a
hidden pointer. Recursive aggregates by value are rejected
(the layout computation detects the cycle); recursion through
pointers is fine. A struct or union containing `bool` fields
cannot be passed to C yet: bool fields are word-sized in NOLL
but one byte in C, which would shift every following field.

## Function pointers

A function type is written `fn(T, U) -> R` (and
`extern "C" fn(T, U) -> R` for the C convention); parameters are
types only, and the return arrow may be omitted for `void`.
Signatures are interned in the type registry, so two spellings of
the same signature are the same type. A function pointer is one
word — a code address — distinct from a data pointer: the two
never convert, a function pointer cannot be dereferenced or
indexed, and `null` is the only non-function value assignable to
the type. Compatibility is exact (parameter count, parameter
types, return type), with one deliberate relaxation: between the
internal and the `extern "C"` conventions, a signature with no
aggregate parameters or return is compatible in both directions,
because for scalars the two conventions are the same register
assignment. Aggregate signatures must match their convention
exactly, since the passing rules differ.

A function name used as a value has its declared signature type.
Only top-level (and block-level) functions may be used this way:
a nested function can capture its defining frame, and a code
address cannot carry that environment — closures do not exist in
the language. Builtin names (`sin`, `print`, ...) are not values.
An indirect call takes its argument and return types from the
variable's signature; the same name called directly still means
the declared function, so a scalar variable may shadow a function
name for value uses while calls keep resolving to the function
unless the variable itself has function type.

## Characters and strings

`char` is a signed 8-bit integer type: size 1, alignment 1,
exactly the C `char` of the x86-64 Linux target (`signed char`
for arithmetic, passed and returned with the usual sign-extended
word representation, like `i8`). A character literal `'a'` has
type `char`; its value is one byte (sign-extended). Conversions
are explicit in the usual places — `to_char(x)` truncates an
integer to 8 bits, `to_i64(c)` / `to_i32(c)` read the
sign-extended value — and literals adapt: `let c: char = 65;`
is legal, `let i: i64 = 'a';` goes through the ordinary integer
widening rule. Arithmetic on `char` promotes to `i64` (as in C);
there is no `char + char` result type.

A string literal has type `*const char` and can be stored in a
`*const char` variable, passed to parameters of that type, and
returned. It cannot be stored in a `*char` variable, indexed
assignment `s[i] = c` and dereference assignment `*s = c` on a
`*const char` are type errors. Indexing a `*const char` yields
`char` and counts bytes, including the terminating NUL at
`length` and any embedded NULs (whose presence is preserved in
the literal's length even though C string functions stop there).

Source text is UTF-8 bytes; `char` names one byte, not a code
point, so a multibyte character in a string occupies one `char`
per byte, and a character literal must be exactly one byte (or
one escape). Supported escapes in both literals are `\n`, `\r`,
`\t`, `\\`, `\"`, `\'`, `\0`, and `\xNN` (exactly two hex
digits). Any other escape is a lexical error.

Arrays of `char` (`[char; N]`) follow the language's uniform
word-slot storage for variables (elements are sign-extended
words, stride 8), while values reached through a `*char` or
`*const char` pointer are single bytes at byte offsets. Mixing
the two views of the same storage (indexing a `char` array
through a `*char` pointer past the first element) is therefore
not meaningful and is documented as unsupported; the layouts
differ only inside noll-owned storage, never for bytes that come
from or go to C strings, which are always byte-packed. Struct
fields of type `char` are one byte at their C-layout offset.

## Heap allocation

`alloc(bytes: i64) -> *u8` allocates uninitialized heap storage
and returns it as the raw-memory pointer type `*u8` (null when
`bytes` is not positive or allocation fails); `free(p: *u8)`
releases any object pointer (null is a no-op). Because `*u8` is
the raw type, it converts freely with every other pointer type:
`let p: *Point = alloc(...)` and `free(p)` both type-check.
Layout and lifetime are the programmer's responsibility, as in
C: the checker tracks no ownership, and accessing freed storage
is undefined behavior.

## Tagged enums and matching

An enum variant may declare payload types
(`enum Shape { Circle(f64), Rect(f64, f64), Unit }`). When any
variant has payloads the enum becomes a tagged object: a word
tag holding the discriminant followed by the active variant's
payloads packed at byte 8 by the alignment rule (the same
layout a C struct `{ int64_t tag; ... }` would have, so tagged
enums classify and cross the C boundary as aggregates).
Construction is `Shape.Circle(1.5)`; `match` selects by tag,
binds payloads, and must be exhaustive or end in a wildcard.
Payload-free enums keep the discriminant-only representation
and their integer conversions and equality. On tagged enums,
equality and `to_*` conversions are type errors — match instead.

## Result and the `?` operator

A tagged enum with one-payload `Ok` and `Err` variants is a
result type. In a function returning such an enum, `expr?`
(where `expr` has a result type) unwraps `Ok` to its payload or
returns `Err` (converted to the enclosing function's `Err`
payload type) from the enclosing function immediately. The
checker enforces the convention: both enums must be tagged, the
variants must be named `Ok`/`Err` with exactly one payload each,
and the payloads must be compatible. There is no generic
`Result[T, E]` — users declare their own enums, which keeps the
type system nominal and the layout explicit.

## Legacy typing

Programs written before annotations existed type-check under one
additional rule: an unannotated function, variable, or parameter
has type `f64`. Comparison results are `bool` in legacy programs
too, but a legacy context reads a `bool` as the number `1.0`/`0.0`
wherever the original language would have produced that number,
so unannotated code observes no change at all. Everything else
— the operator rules, the no-implicit-conversion rule, the literal
rule — already applies to annotated code inside such programs. A
legacy program that calls an annotated function must pass `i64`
arguments (variables, calls, or integer literals) and receives
whatever the annotation declares; using the result where `f64` is
expected requires an explicit `to_f64`. This is the whole
compatibility story for the type system; the migration document
covers syntax.
