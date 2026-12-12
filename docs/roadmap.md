<!--
  Copyright (c) 2026, Voctl
  SPDX-License-Identifier: BSD-2-Clause
-->
# NOLL transformation roadmap

This roadmap records the order in which the transformation from
the 1.0 mathematical language to a statically typed systems
language proceeds, and what "done" means at each boundary. Work is
sequenced so that every increment is independently testable,
leaves the full test suite green (`./nob -t` and
`make -C tests test`), updates the documents it touches, and lands
as its own commit. Nothing is pushed unless asked. A feature
without a semantics section in `docs/language-design.md` (or the
topic document it belongs to) does not get implemented; the
documents lead, the code follows.

## Done: design phase and the type-system foundation

The audit, this document set (`language-design.md`,
`type-system.md`, `memory-model.md`, `modules.md`, `c-interop.md`,
`compiler-architecture.md`, `migration.md`, `roadmap.md`), and the
first implementation increment are in place. The increment
delivers the built-in type vocabulary (`include/noll_types.h`, all
widths recognized), annotation syntax for variables, parameters,
and returns, the type checker (`src/typecheck.c`) integrated as a
driver stage after name resolution, and native `i64` lowering:
IR gained a per-instruction integer kind with explicit cast
instructions, MIR lowering derives slot/parameter/return kinds
from it, the IR interpreter executes 64-bit wrapping arithmetic,
and the AST evaluator gained typed `i64` execution for annotated
code while legacy programs evaluate exactly as before. The IR
binary format moved to version 2 to carry the kind flags.
Acceptance: `tests/test_typed.c` (checker cases and
three-interpreter agreement), typed native programs in the driver
tests, and an `examples/typed_calculator.noll` program checked by
execution. Known limits, stated plainly: only `i64` and `f64`
annotations lower (others are a located checker error); comparison
results are still legacy numeric `1.0`/`0.0`; conversions are the
`to_i64`/`to_f64` builtins; the evaluator's `i64` storage is
double-backed and therefore exact only below 2^53, where the
interpreters and native code are exact at full width.

## Done: boolean semantics, `%`, and the native entry point

`bool` is a genuine type at every layer: `true`/`false` literals,
variables, parameters, returns, `!`, short-circuit `&&`/`||`
(branch lowering in IR, `AND`/`OR` in MIR), and comparisons that
produce `bool` (a dedicated `MIR_VALUE_BOOL`, allocated from the
integer pool, normalized 0/1, with explicit `BTOI`/`ITOB`
conversions). Integer `%` landed with it (truncating remainder,
lowered to the IDIV remainder), conditions in typed functions
must be `bool` (legacy functions keep numeric conditions and read
booleans as 1.0/0.0 at legacy boundaries), and conditions may omit
parentheses. The native entry point is `fn main() -> i32`:
top-level `fn main() -> i32` selects it, the ELF writer exports it
as the entry symbol with the synthetic legacy root renamed away,
and a generated C shim returns its result as the process exit
status (low eight bits, as for C). `i32` annotations are supported
only in that signature (plus `to_i32` conversions); the IR binary
format is version 3. Acceptance was the is_even program from the
task statement returning exit status 0 for 42 and 1 for 41, plus
`tests/test_typed.c` checker/interpreter cases, driver
exit-status tests (including 300 -> 44 and -1 -> 255), and the
full differential suites over legacy programs with comparisons in
arithmetic positions.

## Next: syntax hardening

Make statements in the new dialect require semicolons where the
design calls for them, and decide the remaining entry-point
questions (process arguments for `main`) when the process library
needs them.

## Done: pointers and fixed-size arrays

Pointer types (`*T`, `*const T`, one mutability model), `&x`,
`*p`, `null`, fixed-size arrays with initialization and unchecked
indexing (including indexing through a pointer, without exposing
arithmetic syntax), and flat byte memories in both the IR and MIR
interpreters. Arrays occupy one contiguous frame slot; the
promotion pass and the selector's forwarding cache both respect
aliasing through pointer stores. Acceptance: checker cases for
mutability violations, invalid address-of, and array lengths;
three-interpreter agreement on aliasing, pointer-parameter
mutation, and captured addresses; native driver tests for the
same; and the `pointers`, `arrays`, and `array_sum` examples.
Pointer arithmetic as a language operation, heap allocation, and
arrays passed by value remain future increments.

## Done: C ABI and external functions

`extern "C" fn name(...) -> T;` declarations with fully explicit
types, typechecked like ordinary calls and linked by exact symbol
name through the existing ELF relocations. Supported: all integer
widths (normalized by truncation instructions in IR/MIR and
sign/zero extension in selection), `_Bool` (byte-truncated on
return), `f64`, scalar pointers, and `void` returns; `f32` is
rejected. The System V classification was audited against the
spec — register order, stack layout, alignment, and preservation
already matched — and the audit found and fixed a latent
call-setup layout bug for calls with register-classified integer
arguments plus stack arguments, which the eight-argument C test
exercised for the first time. Acceptance: `tests/c_lib/` compiled
with the system C compiler and linked into eleven NOLL programs
covering zero-to-eight arguments, narrow returns, pointer
mutation, filled arrays, `_Bool`, `f64`, pointer returns, null,
and values live across calls. Variadics and aggregates remain
future work, rejected today.

## Next: heap allocation and the memory interface

Add the allocation interface in the runtime (`alloc`/`free` over
the C allocator, null on failure) and `std.memory` on top of it,
which the extern machinery now makes callable from NOLL either
way. The first file I/O examples follow from it.

## Done: structs, enums, unions, and native layout

Nominal struct/union/enum types with stable identity in a single
registry, computed C-compatible layout (sizes, alignments, field
offsets — verified byte-for-byte against a C reference program),
field access through values and pointers, struct initialization
and by-value copy assignment, nested aggregates, arrays and
pointers as fields, enums with explicit underlying types and
discriminants, and unions with shared storage. Bool fields are
word-sized in this increment (a documented deviation from C
`_Bool` layout).

## Done: System V aggregate ABI (Task 30)

Eightbyte classification (`noll_types_classify`) with the ABI
merge and cleanup rules, register allocation with
whole-aggregate rollback to the stack, mixed INTEGER/SSE
eightbytes, SSE return eightbytes through XMM0/XMM1, and
MEMORY-class returns through the hidden structure-return
pointer — all verified against a real C-compiled aggregate
library (`tests/c_lib/noll_agg_lib.c`) covering nested structs,
arrays in structs, padding-heavy layouts, unions, register
exhaustion in both classes, multiple aggregate arguments, and
values live across aggregate calls. Internal NOLL calls keep a
separate pointer-based convention. There are no vector types,
so SSEUP is implemented but never produced; structs containing
`bool` fields are not yet passable to C (word-sized here,
one byte in C).

## Done: function pointers and indirect calls (Task 31)

First-class function pointers with explicit signatures
(interned in the type registry), function names as values for
top-level functions, indirect calls through variables,
parameters, and returns, exact signature checking with the
documented scalar-only convention relaxation, `extern "C"`
function pointers in both directions (NOLL functions handed to C
callbacks and C function pointers called from NOLL, aggregates
included), and null function pointers compared against `null`.
Nested capturing functions are not values — a code address
carries no environment, and closures remain out of scope. All
four execution paths (AST, IR, MIR, native) implement indirect
calls; native code uses a real `call *%r11` with the pointer
parked across argument setup, never a direct-call rewrite.

## Done: char type and string literals (Task 32)

A real `char` type (signed 8-bit, C-`char`-compatible), character
literals, and immutable NUL-terminated string literals in static
`.rodata` storage with explicit byte lengths (embedded NULs
included), usable everywhere `*const char` is. Byte-exact
loads/stores through char pointers and struct fields, explicit
`to_char` conversion, and C interop through `puts`/`strlen`/
`strcmp`-shaped declarations in both directions. NOLL-owned
`char` variables and arrays keep the uniform word-slot model;
mixing that view with byte pointer indexing into the same
storage is documented as unsupported.

## Done: heap allocation interface (Task 33)

`alloc`/`free` builtins over the C allocator (null on failure
or non-positive size), the raw `*u8` pointer type converting
freely with other pointers, and bump allocation in all three
interpreters. One-byte integer pointer indexing (`*i8`, `*u8`,
`*char`) is byte-stride with byte loads/stores everywhere,
which also fixed word-store clobbering of narrow struct
fields. `bool` fields keep their documented word deviation.

## Done: for loops, break, and continue (Task 34)

C-shaped `for (init; cond; step)` with a loop-scoped initializer
variable, empty clauses allowed, and `break`/`continue` bound to
the innermost loop in all four execution paths; breaking a loop
from inside a nested function is a checker error.

## Done: enum payloads and pattern matching (Task 35)

Tagged enums with payload layouts matching C structs, variant
constructors, and an exhaustive `match` expression with payload
bindings and wildcards in all four execution paths. Tagged
enums pass and return across the C boundary under the eightbyte
classification; equality/conversions on them are rejected in
favor of matching.

## Done: modules and stdlib core (Task 36)

File imports with cycle detection and statement splicing, plus
a noll-written standard library in `std/`: `std.memory` (arena
allocator over `alloc`) and `std.string` (length/equality/copy
helpers and `print_line` over libc `puts`). No visibility or
namespace system yet — names share one scope by design for now.

## Done: dynamic collections (Task 37)

`IntVec` and `StrBuf` in `std/vec.noll`, built on `alloc`/`free`
with geometric growth. Indexing a pointer-typed struct field
(`box.data[i]`) is now correct in IR lowering and in the AST
evaluator — previously it indexed the field's own storage,
which corrupted the pointer field itself.

## Done: Result convention and the `?` operator (Task 38)

`expr?` unwraps `Ok` payloads and propagates `Err` from the
enclosing function across all execution paths, for any tagged
enum pair following the `Ok`/`Err` one-payload convention.
There are no generic result types by design; `examples/result.noll`
shows the pattern.

## Next: C library examples

A NOLL program calling a libc function that takes a struct by
value through a real header-shaped declaration. Acceptance: the
struct-taking libc call working end to end.

## Then: modules, separate compilation, and the library

Module declarations, imports with visibility, `-c` object output
through the existing ELF writer, interface-derived rebuilds, and
`std.io`, `std.string`, `std.memory`, and `std.file` written in
NOLL on top of the runtime primitives. The `print`/`input` builtins
are redesigned into typed library functions here, with the old
spellings kept as deprecated aliases until the migration document
says otherwise. Acceptance: the example applications from the
design brief in `examples/` — argument parser, file reader, file
copier, string utility, grep-like tool — each compiled from
multiple files and run against the system utilities they mirror.

## Performance work, interleaved

Performance is measured, not asserted. The call-overhead work
(per-call-site register preservation, direct float argument
moves, and branch fusion, worth 22-42% on call-heavy programs)
is the recorded baseline. Integer benchmarks join the
suite with the `i32` increment, since native integer arithmetic is
the feature those programs need. The known next costs are the
`movsd` copy chains in straight-line floating code (copy-aware
coalescing in the allocator) and, after aggregates, aggregate
passing costs. A full SSA reconstruction with phi nodes and a
proper mem2reg is scheduled only after the typed IR and memory
model are stable, because building SSA over moving type and
pointer rules would freeze the wrong invariants into the most
expensive pass to change.

## Explicitly deferred decisions

Nested functions and captures keep their static-link semantics
and coexist with function pointers (top-level functions as
values); replacing them is no longer under consideration.
Conversions remain spelled `to_i64`/`to_f64`/etc. — no `as`
cast syntax is planned. `for` loops, `break`/`continue`, and
string literals have landed with full semantics sections in
the language and memory-model documents. Slices remain
undeveloped (indexing and pointers cover the current use
cases). Generics, traits, classes, exceptions, and garbage
collection are out of scope for this roadmap altogether, per the
language-design document's closing section.
