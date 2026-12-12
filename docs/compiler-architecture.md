<!--
  Copyright (c) 2026, Voctl
  SPDX-License-Identifier: BSD-2-Clause
-->
# NOLL compiler architecture

The compiler is a single C11 program with no dependencies beyond
the C standard library, libm, and (for the final link) the system
linker. It compiles NOLL source through a sequence of representations
that get steadily more machine-shaped, and every stage boundary is
validated: each representation has a validator, and the driver runs
the validators as part of normal compilation, so a bug in one stage
is caught at that stage's boundary with a diagnostic naming it,
rather than surfacing as wrong machine code. The differential test
suite runs the same programs through the AST evaluator, the IR
interpreter, the MIR interpreter, and the native backend, and
compares results, which is what keeps the layers from drifting
apart as the language grows types.

## Pipeline

The frontend is a hand-written lexer (`src/lexer.c`) producing
located tokens, a recursive-descent parser (`src/parser.c`) building
the AST (`include/ast.h`), the legacy name-resolution pass
(`src/semantic.c`), and the type checker (`src/typecheck.c`), which
runs after name resolution and before any lowering. The type
checker is where the rules in `docs/type-system.md` live; it
rejects ill-typed programs and unsupported annotations with
located diagnostics, and it is the only stage that knows about
source-level types beyond what lowering needs.

IR is a flat instruction list per function with explicit temps,
variable ids, captures, and labels (`include/ir.h`). Since the
typed increments, every IR instruction carries a three-way kind
(float, integer, or boolean — the `is_int`/`is_bool` flag pair),
constants carry an `int_value` beside the legacy double, and
explicit conversions are `IR_CAST` instructions with both endpoint
kinds recorded. Integer modulo is `BINARY_MOD`, lowered only for
integer operands, and `to_i32` is a dedicated `IR_TRUNC32`
instruction (truncate to the low 32 bits, sign-extend). The IR interpreter executes this
form directly, with int64 arithmetic (wrapping, truncating
division) beside the original double arithmetic, and — since the
pointer/array increment — over a flat byte memory: variables live
at byte addresses in a shared buffer, `IR_ADDR` materializes a
variable's address, and `IR_LOAD_MEM`/`IR_STORE_MEM` read and
write through address temporaries, which is what makes aliasing
through pointers work identically in every interpreter. Array
variables carry their length on their `DECLARE` instruction. The IR optimizer
folds constants and propagates copies only within basic blocks and
only for floating-point instructions in the current increment —
integer instructions are a barrier to folding, which is a
conservative choice the optimizer's own tests pin down. IR also has
a binary serialization (`src/ir_serialize.c`, format `NOLL` version
5 since the C-ABI increment; older versions are rejected cleanly) used
for testing round-trips, not for distribution.

MIR (`include/mir.h`) is the machine-independent backend IR:
explicit basic blocks in CFG form, virtual registers, local slots,
and per-instruction value kinds (integer, float, or bool — booleans
are a distinct kind allocated from the integer register pool and
stored normalized as 0/1 in a register or word slot, with explicit
`BTOI`/`ITOB` conversion instructions where a checked conversion
crosses the boundary). Comparisons in typed code lower to a
boolean `CMP` directly; the legacy float result is produced by an
explicit conversion at the legacy boundary, never by typing the
comparison itself as a float.
MIR lowering from IR now derives slot, parameter, and return kinds
from the IR kind flags, so an `i64` variable occupies an integer
slot and an `i64` function returns through the integer path all the
way to selection. Pointers lower to `MIR_ADDR` (a slot's address as
an integer register), `MIR_LOAD_MEM`, and `MIR_STORE_MEM`; array
slots carry their length in the MIR slot and occupy one contiguous
frame allocation. The slot-promotion pass refuses to promote a
slot whose address is taken (or that is an array), because a store
through a pointer would bypass the register — the same aliasing
reason the selector's local forwarding clears its cache on any
store through a pointer. The MIR interpreter mirrors the IR
interpreter's flat-memory design. MIR has its own interpreter, validator (including
a kind inference check that recomputes every register's kind from
its definitions), liveness analysis, interference graph, and
linear-scan allocator with spilling — unchanged in structure by
the typed increment, because the allocator already allocated
integer and floating registers from separate pools. A local-slot
promotion pass (`mir_promote_locals`, effective mem2reg for
slot-stored-before-loaded variables) runs between lowering and
allocation.

## Backend

The x86-64 backend describes its target in `include/x86_target.h`:
System V register classes, argument indices, caller/callee-saved
status, and the default abstract-to-physical mapping (which keeps
RAX, RDX, and XMM0 implicit and R10 reserved as the static link).
Instruction selection (`src/x86_select.c`) lowers allocated MIR to
machine IR with two-address forms, SSE2 floating operations, signed
integer compares, IDIV through RAX/RDX, and `CMP→ITOF→BRANCH`
fusion. Stack frames (`src/x86_frame.c`) assign RBP-relative slots
with the invariant that the body is 16-byte aligned at every call.
ABI lowering (`src/x86_abi.c`) classifies arguments per register
class, generates the entry moves and call sequences, preserves
exactly the caller-saved registers live across each call site
(computed by a physical-register liveness pass over the machine
IR), and handles the static-link chain for nested functions and
captures. External C calls are a distinct call kind end to end —
function id `-2` (exact symbol name) versus `-1` (runtime builtin,
linked as `noll_<name>`) — sharing the System V classification
with internal calls but never receiving a static link and never
passing through the builtin name check. Narrow integer types are
normalized by `IR_TRUNC`/`MIR_TRUNC` instructions (width and
signedness encoded in the instruction) inserted by IR lowering
wherever a narrow value is defined; the selector emits the
corresponding `movsx`/`movzx`/`movsxd` forms. The emitter (`src/x86_emit.c`) encodes instructions with
canonical forms verified against the GNU assembler during
development, a RIP-relative constant pool (16-byte aligned,
including the sign-mask entry used by floating negation), and
relocations recorded for the ELF writer (`src/x86_elf.c`, ET_REL
objects with deterministic symbols and an internal validator).
The driver (`src/driver.c`) orchestrates the stages, prints
stage-tagged diagnostics with source snippets, invokes the system
linker in exactly one place, and builds executables through a
generated C shim for the legacy program form.

## Where types live now, and what happens next

Today the type information that survives the frontend is a single
bit per IR instruction, per variable, and per function return —
enough to keep `i64` and `f64` separate through allocation,
selection, and the ABI, which is the whole of the current increment.
The type checker retains full `NollType` information (all widths,
signedness, bool, void) and rejects what the backend cannot yet
lower. The next increments widen the surviving representation:
`i32`-family widths need sign-extension rules in selection and
ABI handling, `bool` needs its own kind or a defined int
representation, and pointers and aggregates need layout types in
MIR slots. Each widening lands behind the same validators and
differential tests. A full SSA form with phi nodes is explicitly
deferred until the typed IR and the memory model are stable;
`mem2reg` in its current limited form plus the allocator's move
coalescing carry the performance load until then.

## Aggregate ABI lowering

Layout and classification live in one place, `noll_types_layout`
and `noll_types_classify` in `src/noll_types.c`: nominal registry
entries carry field offsets, sizes, and alignments, and
classification recursively merges field classes at their real
offsets into at most two eightbytes (plus the MEMORY verdict).
The metadata then travels with call instructions through every
layer — IR (serialized in format v6), MIR, allocated MIR, and
Machine IR all carry per-argument sizes/classes and return
metadata — while internal calls ignore it, because internal
aggregate parameters and results are pointer-based at the IR
level (a hidden result pointer as the first parameter, aggregate
parameters as the address of a caller copy, copied field-wise at
entry). Only `extern "C"` calls consume the classification:
`build_call_setup_agg` in `src/x86_abi.c` allocates eightbytes to
GP/XMM argument registers with whole-aggregate rollback to the
stack, stages SSE eightbytes through the stack like scalar
floats, places MEMORY-class results behind a hidden
structure-return pointer in RDI, and unpacks register returns
from RAX/RDX/XMM0/XMM1 into the result slot. The ABI validator
rebuilds the same sequences through the same builder and compares
instruction by instruction, so the aggregate path is checked
exactly like the scalar one.

Indirect calls reuse the direct-call machinery with two extra
instructions (`FUNC_ADDR` materializes a code address — a
RIP-relative LEA with its own relocation kind — and
`INDIRECT_CALL` carries the pointer as an explicit operand
through MIR and Machine IR). The ABI builder parks the pointer
in R11 across argument setup (it is not an argument register,
and its previous content is restored from the preserved set), so
the emitter's `call *%r11` form needs no dispatch. Parameter
kinds are recorded explicitly on IR functions (`parameter_kinds`,
format v8) so unused parameters keep their declared kind through
MIR validation instead of being guessed from uses.

String literals ride a module-level string table (bytes plus
explicit lengths) that is copied at every layer — IR (format
v9), MIR, allocated MIR, Machine IR — while `STR_ADDR`
instructions carry only an index. The emitter appends the table
after the constant pool in `.rodata` and records a dedicated
`STR_PC32` relocation against the section symbol, so literals
have correct addresses after linking with no runtime help.
Single-byte memory operations (char loads/stores through
pointers and struct fields) are a distinct marker on
`LOAD_MEM`/`STORE_MEM` (`int_value == 1`) that survives IR, MIR,
and rewriting; the selector lowers byte loads to `MOVSX` and
byte stores to 8-bit stores, and both interpreters implement
them with one-byte bounds checks. `char` variables and array
elements keep the word-slot representation of every narrow
integer type.

## Testing architecture

Every stage has a unit test file under `tests/`, discovered by the
build (nob walks the directory; the Makefile uses a wildcard).
Differential tests are the spine: `test_native_diff` generates
programs and compares the AST evaluator against native execution,
the interpreter differential test compares AST, IR, and MIR
interpreters, and feature tests (functions, blocks, booleans,
runtime, driver, x86 stages) pin each layer's contract. The typed
increment added `tests/test_typed.c`, which checks parser
annotations, checker accept/reject cases, and three-interpreter
agreement on typed programs, plus native typed programs in the
driver tests. No timing assertion exists in the correctness
suite, by design.
