<!--
  Copyright (c) 2026, Voctl
  SPDX-License-Identifier: BSD-2-Clause
-->
# NOLL and C interoperability

NOLL is compiled to native code that follows the System V AMD64
ABI for external calls, which is also the C ABI on the target
platform. Interoperability is therefore not a translation layer:
a NOLL function and a C function with corresponding signatures call
each other directly, register for register, and a NOLL program
links against libc and any other C library with the ordinary
system linker. This document defines the declaration syntax, the
type mapping, and the limits of the supported surface. Scalars,
pointers, and `void` returns are implemented and tested against a
real C-compiled object file; variadics and function
pointers are sequenced future work and are rejected today.

## Declaring external functions

An external function is declared, not defined:

```noll
extern "C" fn puts(s: *const i8) -> i32;
extern "C" fn strlen(s: *const i8) -> u64;
extern "C" fn abs(n: i32) -> i32;
```

The declaration carries no body, every parameter must carry an
explicit type, and the return type must be written explicitly
(`void` returns are written `-> void`). Only the `"C"` linkage
string is accepted. Calling an extern function is an ordinary,
fully type-checked call; the symbol name is preserved exactly in
the object file as an undefined symbol with a `PC32`/`PLT32`
relocation, and the system linker resolves it. Declaring the same
name twice, or defining a NOLL function with the same name as an
extern declaration, is a compile-time error. There is no implicit
conversion between incompatible pointer types (the mutability
rule of `docs/type-system.md` applies: `*T` may flow into
`*const T`, never back), and no integer-to-pointer conversion of
any kind. String literals do not exist yet, so C string functions
are called with pointers to caller-managed storage; nothing
invents a hidden string representation for you.

Internally, an extern call is distinguished from both kinds of
internal call in every intermediate representation: function id
`-2` (external by exact name) versus `-1` (a NOLL runtime builtin,
linked as `noll_<name>`) versus non-negative ids (internal NOLL
functions, which additionally receive the R10 static link when
they are nested — extern callees never do). The validators at
each stage accept `-2` only with a present symbol name; arity and
type checking against the declaration happen in the typechecker,
which is the only stage that retains the signature.

## Supported types and their C representation

The supported surface is the scalar types below plus pointers to
them and `void` returns. Every integer type is stored in NOLL as a
sign- or zero-extended 64-bit value in a general-purpose register
or word slot, truncated to its width at every definition that
produces it (assignments, arithmetic results, calls, returns), so
the low bits a C callee reads are always the correctly wrapped
value, and values a C callee returns in the low bits of RAX are
re-extended on the NOLL side before use.

| NOLL type | C type | passed in | returned in | noll-side normalization |
|---|---|---|---|---|
| `i8`/`u8` | `signed char`/`unsigned char` | GP register, low byte | RAX low byte | sign/zero-extended from 8 bits on return |
| `i16`/`u16` | `short`/`unsigned short` | GP register, low word | RAX low word | sign/zero-extended from 16 bits |
| `i32`/`u32` | `int`/`unsigned int` | GP register, low dword | RAX low dword | sign/zero-extended from 32 bits |
| `i64`/`u64` | `long long`/`unsigned long long` | GP register | RAX | none (full width) |
| `bool` | `_Bool` | GP register, low byte 0/1 | RAX low byte | truncated to one byte (0/1) on return: the byte is read, the rest discarded |
| `f64` | `double` | XMM register | XMM0 | none |
| `*T`, `*const T` | `T*`, `const T*` | GP register | RAX | none (raw address) |
| `void` | `void` | — | — | — |

`f32` is not supported yet and is rejected with a diagnostic
naming the type; the backend's float kind is binary64 throughout.
A NOLL `bool` is a normalized 0/1 in a full register or word slot
internally, which is exactly the low byte a C `_Bool` parameter
expects; in the other direction a C `_Bool` result is truncated
to its low byte (any nonzero byte becomes `true`) before it is
used, because the ABI defines only AL for `_Bool` returns.

## Calling convention

Argument classification follows System V: each argument is
classified independently per class (integer and pointer arguments
consume RDI, RSI, RDX, RCX, R8, R9 in order; `f64` arguments
consume XMM0-XMM7), and arguments beyond the sixth GP or eighth
XMM register go on the stack at `[rsp]`, `[rsp+8]`, ... in
declaration order. At the moment of the `call`, `rsp` is
16-byte aligned (the frame invariant the internal convention
already maintains), the return address sits at `[rsp]` in the
callee, and the caller owns the stack argument area. Caller-saved
registers are preserved around the call exactly when a value in
them is live across it (computed per call site by liveness over
the machine IR); callee-saved registers follow the ABI in both
directions — a NOLL callee saves the ones it uses, and a C callee
preserves the ones NOLL relies on.

Variadic functions are not supported: there is no declaration
syntax for them, the AL register is never set up, and calling one
through a fixed-arity declaration would be a lie the compiler
refuses to tell. `long double` and C++ symbols are rejected
rather than approximated. Function pointers are supported in
both directions (see below).

Aggregate arguments and returns follow the System V AMD64
classification. Each aggregate is split into eightbytes; every
field contributes its class (integer/pointer fields INTEGER,
`f64` fields SSE) at its real offset, and eightbytes merge with
the ABI rules (INTEGER wins over SSE; a MEMORY eightbyte — or a
size over sixteen bytes — makes the whole argument MEMORY).
Register classes are allocated independently: INTEGER eightbytes
take GP argument registers, SSE eightbytes take XMM registers,
and an aggregate that does not fit entirely in the remaining
registers is rolled back to the stack as a whole, never split.
Returns mirror this through RAX/RDX and XMM0/XMM1; MEMORY-class
returns use a hidden structure-return pointer passed as the first
GP argument, with the pointer also returned in RAX. There are no
vector (SSEUP) types in the language, so SSEUP never arises on
the wire today; the classifier implements the merge and cleanup
rules for completeness. Bool fields stay word-sized (the known
deviation from C `_Bool` layout), so a struct containing `bool`
fields must not be passed to C yet.

Internal noll-to-noll aggregate calls deliberately do not use this
convention: aggregate parameters arrive as a pointer to a caller
copy and aggregate results are written through a hidden result
pointer, both lowered at the IR level. The C convention applies
only at `extern "C"` boundaries, which is the one place the two
languages meet.

One audit finding is worth recording because it affected internal
calls too: the call-setup layout for stack arguments and staged
float arguments must account for the bytes occupied by the
register-argument pushes that precede it. That accounting is now
explicit in `build_call_setup` (the reserved area includes the
push bytes, and early stores are offset by them), so eight-argument
calls of either convention lay out their stack arguments at the
addresses the callee actually reads.

## Linking

An executable is produced by compiling the program, then invoking
the system linker with the object file, the NOLL runtime archive,
any user-supplied C objects or libraries, and libm:

```sh
noll main.noll --extern-object libhelper.o --extern-lib libfoo.a -o app
```

`--extern-object` and `--extern-lib` may be repeated and take
shell-safe paths (the driver validates them before building the
link command). An undefined symbol at link time is reported by
the system linker verbatim, naming the missing C function.
Compiling with `-c` produces a relocatable object in which extern
references remain undefined symbols and exported NOLL functions
are global symbols, ready to link into a C program; a NOLL
`fn main() -> i32` in such an object is exported under the name
`main` and will collide with a C `main` if both are linked, which
is the linker correctly telling you to pick one entry point.

## Function pointers

A function-pointer type names its signature and convention:
`fn(i64, i64) -> i64` internally, `extern "C" fn(i64, i64) -> i64`
at the C boundary. Both directions are tested against real
C-compiled objects (`tests/c_lib/noll_fp_lib.c`): NOLL passes its
own functions to C callbacks, C returns function pointers that
NOLL calls indirectly, and aggregates travel through callbacks
under the classification rules above. Passing a NOLL function to
C requires a scalar-only signature (the conventions coincide
there); an aggregate-signature NOLL function must not be handed
to C, because C would classify the arguments by eightbytes while
NOLL expects its internal pointer convention. The checker rejects
that conversion. Calling through a null function pointer is
undefined behavior, as with data pointers. The `alloc`/`free`
builtins are ordinary runtime calls (`noll_alloc`/`noll_free`
over `malloc`/`free`); a C allocation must be released with
`free`, and memory from `alloc` may be handed to C freely.

## Strings and characters

A NOLL string literal is a `*const char` pointing at
NUL-terminated bytes in `.rodata`, ready for ordinary C string
functions. The test fixture (`tests/c_lib/noll_str_lib.c`)
exercises `puts`/`strlen`/`strcmp`-shaped calls through
`extern "C"` declarations; the declarations are written by hand
(no header parsing exists), and the checker trusts them as
usual. `char` parameters and returns follow the narrow-integer
rules: a `char` argument is sign-extended into its eightbyte and
a `char` result is read back as a signed byte, matching C
`char` on x86-64 Linux. Embedded NULs are preserved in the
literal internally; C callees observe the usual C view.

## Limits

The supported surface today is fixed-arity scalar, pointer, and
aggregate functions in both directions, tested against real
C-compiled libraries (`tests/c_lib/noll_test_lib.c` for scalars and
`tests/c_lib/noll_agg_lib.c` for aggregates: one- and two-eightbyte
structs, mixed integer/float eightbytes, nested structs, arrays in
structs, padding-heavy layouts, unions, register-exhaustion
rollback for both register classes, MEMORY-class returns through
the hidden pointer, and multiple aggregate arguments). Variadics
(`printf` and friends) and thread-local or
floating-point-environment details are out of scope. A NOLL program must not call a C function through a
signature that lies about the argument types: the ABI will
happily pass the wrong thing, and the fault will be the program's,
at the instruction that reads it. The checker trusts the extern
declaration the programmer wrote, which is the same trust C
places in a header.
