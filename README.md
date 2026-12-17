# NOLL

<img src="docs/noll.png" alt="NOLL logo" width="96">

NOLL is an experimental, statically typed systems programming
language with a native x86-64 compiler written in C11. It has no
dependencies beyond the C standard library, libm, and (for the
native backend) the system linker.
It started as a small mathematical language (that dialect still
compiles and runs unchanged) and has grown into a general
purpose language with a genuine type system: integer widths
`i8`–`u64`, `f64`, `bool`, `char`, typed pointers (`*T`,
`*const T`), fixed-size arrays, nominal structs/unions/enums
with C-compatible layout, payload enums with `match`, function
pointers, immutable string literals, heap allocation
(`alloc`/`free`), file imports, and a noll-written standard
library in `std/` (`std.memory` arena allocation,
`std.string`, `std.vec` growable collections).

The compiler is built in layers, and the same language exists
in all of them: an AST evaluator, an IR with its own
interpreter, optimizer and binary serialization format, a
machine-independent MIR with liveness analysis and linear-scan
register allocation, and a native x86-64 backend (target
descriptions, instruction selection, SysV ABI lowering,
aggregate eightbyte classification, frame generation, a
machine-code encoder, and an ELF64 writer). The test suite
runs identical programs through every layer and compares the
results, which is how the layers are kept in agreement.

The driver still reports version 1.1.0. This document describes
the implementation as it is today; if a sentence here disagrees
with the code, the code is right and the document is a bug.

Type annotations are checked by a type checker that runs as a
compiler stage, and every integer width goes through the whole
IR/MIR/x86-64 pipeline with explicit `to_*` conversions where
the types do not already fit. Comparisons produce a genuine
`bool`, conditions in typed code must be `bool`, and `&&`/`||`
short-circuit. Pointers and fixed-size arrays work as you
would expect from the types: `*T` is mutable, `*const T` is
not, and indexing is unchecked. Structs, unions and enums
have the same layout as the corresponding C types, which the
tests verify byte for byte against a C program, and they can
be passed to and returned from C functions under the usual
System V classification. Enums can carry payloads and are
consumed with `match`, which the checker requires to be
exhaustive. Functions can be used as values through function
pointer types, and C callbacks work in both directions.
Heap allocation is explicit: `alloc` returns a `*u8` raw
pointer and `free` releases it. Programs are built from files
with `import "path";`, and `std/` contains a small library
written in NOLL itself (arena allocation in `std/memory.noll`,
string helpers in `std/string.noll`, growable `IntVec` and
`StrBuf` in `std/vec.noll`). A top-level `fn main() -> i32`
compiles to an executable whose exit status is the return
value, while a program without one prints the value of its
top-level block, as 1.0 programs always did.

What is not there yet: generic types, first-class closures,
namespaces or visibility for imports, variadic calls, `f32`,
and targets other than Linux x86-64. `docs/migration.md`
lists what changed for annotated code, and `docs/roadmap.md`
tracks what is planned. The design documents in `docs/` are
where the details live; this README is a summary.

## What NOLL is intended to do

NOLL programs are blocks of statements. There is no garbage
collector and no hidden allocation: heap memory comes from
`alloc` and goes back with `free`, string literals are
immutable bytes in read-only storage, and there are no
implicit conversions between integers and floats.

The implementation favors boring representations. The IR is a
flat instruction list, MIR has explicit basic blocks and plain
virtual registers, and each pass does the smallest correct
thing it can: the optimizer only folds what it can prove
inside a basic block, the allocator uses a conservative
interval hull, and the selector refuses operand combinations
it cannot encode instead of guessing. When two layers
disagree, the differential tests are meant to catch it first.

## Building NOLL

The build system is a single-file builder, `nob.c`, in the style
where the builder is itself compiled from C:

```sh
cc -o nob nob.c
./nob -t
```

To install the compiler and runtime library into a prefix
(`/usr/local` by default), use the top-level Makefile:

```sh
make install            # may need sudo for the default /usr/local prefix
make install PREFIX=$HOME/.local   # user-owned alternative, no sudo needed
```

With a `$HOME/.local` install, make sure `~/.local/bin` is in your
`PATH` (most desktop Linux setups already include it).

This copies `noll` to `$PREFIX/bin` and
`libnollruntime.a` to `$PREFIX/lib`; the driver finds the runtime
archive next to the executable or in the sibling `lib` directory,
so installed binaries work from any working directory. Without
installing, run `build/noll` from the repository root, where it
finds `build/libnollruntime.a` directly. `NOLL_RUNTIME_LIB` can
point the driver at a runtime archive in a nonstandard location.

`./nob` builds the compiler (`build/noll`), the runtime static library (`build/libnollruntime.a`,
compiled from `runtime/noll_runtime.c` with the same C compiler and
archived with `ar`), and the test binaries when `-t` is given. The
builder needs a working C11 compiler and `ar`. Building the
runtime from a clean checkout needs nothing else; linking a native
executable needs the system C linker, which the driver invokes as
`cc`.

Running the full test suite additionally uses the system
`readelf`/`objdump` binaries (from binutils) in the ELF writer
tests on Linux x86-64; without them those specific checks fail
rather than being skipped, because a release should be tested on
the platform it targets.

```sh
make -C tests test
make -C tests clean
```

The Makefile in `tests/` builds every test against the compiler
sources directly and is an alternative to `./nob -t`, not a
separate implementation.

## Running the compiler

The same binary is both the REPL and the native compiler driver.
With no arguments it starts the REPL. With any argument it acts as
the compiler:

```
Usage: noll [options] input.noll [-o output]
       noll -c input.noll [-o output.o]
       noll --version
       noll --help
```

`noll --version` prints `noll 1.1.0`. A normal compilation takes a
`.noll` source file and produces a native Linux x86-64 executable
that prints the program's result:

```sh
printf '{ let x = 10; let y = 20; x + y * 2 }\n' > example.noll
./build/noll example.noll -o example
./example
# 50
```

With `-c` it stops after the ELF object stage and writes a
relocatable object instead of linking:

```sh
./build/noll -c example.noll -o example.o
readelf -h example.o
```

Compilation failures are reported as
`noll: error: <stage>: <message> at line <n>, column <m>` on
stderr with a nonzero exit status. The stages are named after the
pipeline steps below (parse, semantic, ir-lower, mir-lower,
allocate, rewrite, select, frame, abi, emit, elf, link), so a
failure points at the pass that produced it. There are also opt-in
dump flags for debugging a compilation: `--dump-mir`,
`--dump-machine`, and `--dump-code` write MIR, Machine IR, and a
hexdump of the emitted bytes to the given files. `--no-optimize`
disables the IR optimizer, which is otherwise on by default.

The REPL evaluates statements as they are entered, carries one
environment across lines, and adds two symbolic forms that are not
part of the language proper: `simplify(expr)` and
`diff(expr, x)`, which print the simplified expression and its
derivative with respect to `x`:

```
$ ./build/noll
diff(x^2 + 3*x, x)
2 * x + 3
simplify(x + 0)
x
exit
```

## The language

The unannotated dialect is the original 1.0 language, and it is
still fully supported: in unannotated contexts every value is an
IEEE double, exactly as described here. Annotated code adds the
typed features listed in the status section above; the design
documents describe both dialects precisely.

There is exactly one value type in the legacy dialect: IEEE doubles. Integers in source
text are just doubles that happen to be whole, boolean literals
`true` and `false` are `1` and `0`, and every operator produces a
double. Division by zero and other non-finite results are errors
in the interpreters; native code has no error channel yet and
propagates IEEE values instead, which is discussed under known
limitations below.

Expressions are built from number literals, identifiers,
parenthesized expressions, unary `+`, `-` and `!`, function calls,
arithmetic (`+`, `-`, `*`, `/`, and `^` for power, right-associative
and binding tighter than unary minus on its left), comparisons
(`==`, `!=`, `<`, `<=`, `>`, `>=`, all yielding `1` or `0`), and
the logical operators `&&`, `||` and prefix `!`, which also yield
`1` or `0` and short-circuit: `false && (1 / 0)` is `0`, not an
error, in every implementation.

Statements are expressions, `let` bindings, assignments, function
declarations, blocks, `if`/`else` chains, `while` loops, and
`return`. A block introduces a lexical scope, and its value is the
value of its last value-producing statement; `let` and function
declarations do not produce a value, so a block ending in a `let`
is worth `0`, as is an empty block. `let` creates a binding in the
current scope (rebinding the same name in the same scope replaces
it), `let x = ...` in an inner block shadows instead of assigning,
and plain assignment `x = ...` updates the nearest enclosing
binding and is an error if none exists. Function declarations in a
block are hoisted: they are visible throughout the block, which is
what makes mutual recursion work, at the price that a call between
two declarations of the same name resolves to the later one
everywhere in that block.

```noll
{ fn square(x) { return x * x }
  let total = 0
  let i = 1
  while (i <= 100) { total = total + square(i); i = i + 1 }
  total }
```

prints `338350`, the sum of squares from 1 to 100. Recursion is
ordinary self- or mutual calls from a fresh activation each time,
with the interpreters capping call depth at 256 and total loop
iterations per statement at 100000, so runaway programs fail with a
limit error instead of hanging or overflowing the C stack.

Nested functions can refer to variables from enclosing functions.
Those variables are shared cells, not copies: two nested functions
created in the same outer call see each other's writes, and a
second call to the outer function gets a fresh cell. The limit is
that functions are not values anywhere in the language — they
cannot be stored, passed, or returned — so a nested function is
only callable while its defining activation is still on the stack.
Trying to call one after the defining call has returned is an
error in the interpreters (the frame is gone) and is prevented by
the frontend in native code by the same scoping rules, because
there is no way to write an escaping closure in the source
language in the first place.

```noll
{ let c = 0
  fn inc() { c = c + 1; return c }
  inc(); inc(); c = 10; inc() }
```

evaluates to `11` in every implementation: the first two calls
bring `c` to 2, the owner then assigns 10, and the third call
increments the shared cell. This case used to be a known native
bug before static links were implemented (see the backend
sections); it is now part of the differential corpus.

Output is the `print(x)` builtin, which writes the value followed
by a newline and returns it, and input is `input()`, which reads
one double from standard input (the interpreters report an error
when input is exhausted or unparseable; native code returns 0 in
that case, like the other IEEE divergences below). With those two,
an interactive calculator is a few lines: read an operation code
and two numbers with `input()`, compute with `calc`, and `print`
the result — see `examples/interactive_calculator.noll`.

The builtins are the single-argument math functions `sin`, `cos`,
`tan`, `asin`, `acos`, `atan`, `sqrt`, `abs`, `log`, `log10`,
`log2`, `exp`, `floor`, `ceil` and `round`, plus two-argument
`pow`, with `^` as operator syntax for the same operation. They
shadow user functions of the same name, because the frontend
decides builtin-versus-user at call sites by name during lowering.
In the interpreters, domain errors and non-finite results from
builtins are runtime errors; in native code the runtime wrappers
pass libm behavior through unchanged.

Symbolic operations live in the REPL and in the library modules
behind it: `simplify` rewrites an expression with a conservative
set of algebraic identities (deliberately not `x + 0` or `x * 0`
for unknown `x`, because of signed zero), and `diff` differentiates
with respect to a named variable and simplifies the result.
Differentiation is over the expression itself, not over program
state.

## Compiler architecture

The pipeline has one frontend and then a sequence of representations
that get progressively closer to the machine. Every stage validates
its input, runs its transformation, and validates its output before
the next stage is allowed to see it, because a bug in an early pass
is easiest to catch at the boundary where it happens.

```
source → lexer/parser → AST → semantic analysis → IR
       → IR validation/optimization → IR interpreter
       → MIR lowering → MIR validation
       → liveness + interference + linear-scan allocation
       → allocated MIR (rewrite with spill code)
       → x86-64 Machine IR (instruction selection)
       → stack frames + SysV ABI lowering
       → machine-code emission → ELF64 object → system linker
       → executable
```

The AST evaluator is the semantic reference. The IR and MIR
interpreters are required to agree with it on every program the
differential tests construct, and the native backend is required
to agree with all three. The documentation for the intermediate
forms lives in `docs/ir-spec.md` (the IR), `docs/ir-format.md`
(the binary IR format), `docs/mir.md` (MIR, liveness, allocation
and the allocated form) and `docs/x86-backend.md` (target model,
selection, frames, ABI, emitter, ELF writer, runtime and driver).

## Frontend and semantic analysis

The lexer produces tokens with one-based line and column
positions, and the parser is a hand-written recursive-descent
parser that stamps locations onto AST nodes and reports the first
error it hits, with position, instead of recovering. The AST is a
plain tagged-union tree of expressions and statements; function
bodies are statements, so a function returning an expression and a
function with a block body are the same shape by the time semantics
sees them.

Semantic analysis walks the tree with an environment of scopes
that mirrors the evaluator's: it resolves every variable reference
to the nearest enclosing `let` or parameter, checks that assignment
targets exist, that parameters are not duplicated, that calls name
either a declared function or a builtin with the right number of
arguments, and that block-level function declarations are hoisted
the same way the evaluator hoists them. It reports the first
problem with the statement or expression responsible and its
location, and the driver stops there. Semantic analysis is
deliberately the same scope discipline in all three frontends
(AST evaluator, IR lowerer, semantic checker) because the three
places that resolve names are exactly where a language like this
usually starts to disagree with itself.

## AST evaluator

The evaluator is a tree-walking interpreter over chained
environments. Blocks push a child scope, `let` writes the current
scope, assignment walks outward to the nearest binding, and
function declarations are registered in the block's scope before
any statement in the block runs, which gives hoisting and mutual
recursion. Calls evaluate arguments left to right, bind them in a
fresh child scope of the environment the function was declared in,
and convert a dedicated return status back into a value at the
call boundary; the same status propagates through blocks, branches
and loops without any global state. Logical operators
short-circuit by evaluating through branches rather than as plain
binary operations, which is visible in the IR lowering too.
Closures in the evaluator are just environments: a nested function
captures the scope chain it was declared in, and because functions
are not values, that chain is always still alive when the function
can be called.

## IR design and validation

The IR is a flat list of instructions per function, and it is the
first form where the evaluator's implicit structure becomes
explicit. Operands are numbered temporaries; temporary 0 is a
mutable result slot rewritten by value-producing statements and
read by the implicit return at the end of a function, which is how
block-result rules become instructions instead of conventions.
Variables have per-function ids separate from temporaries, with
`DECLARE` (creating a binding) distinguished from `STORE`
(writing an existing one), so the validator can reject
use-before-declaration statically. Function ids are module-unique,
calls carry the callee's id, and builtins are the only calls
dispatched by name. Nested functions get capture descriptors that
say *which* enclosing function's variable a local id aliases;
captures are flattened at lowering time so a three-level nest
points straight at the owning frame. The IR interpreter resolves a
capture by walking the live frame stack to the nearest activation
of the owning function, which is also its limitation: there is no
way to call the function once that frame is gone, and the frontend
makes sure such a program cannot be written.

Validation is structural (metadata, operand shapes, label
uniqueness, function existence) plus two definite-assignment
analyses over the control-flow graph, for temporaries and for
variables. A value defined on only one branch is not defined
after the merge, and the validator says so even though unreachable
instructions are tolerated, which is what lets an implicit return
after an explicit one survive lowering. The IR has a versioned
binary serialization format (`NOLL`, version 1, little-endian,
explicit widths, no raw structs) with a hardened reader: counts are
bounded against the remaining input, strings are length-limited,
trailing bytes are rejected, and the decoded module must pass the
same validator. Serializing twice is byte-for-byte deterministic,
and round-tripping preserves bytes. See `docs/ir-format.md`.

## IR optimization

The optimizer works on a deep copy and validates the result before
returning it. Passes run in a fixed order: unreachable-code
elimination, constant folding and propagation within a single
basic block, copy propagation with the same block-local discipline,
algebraic simplification restricted to identities that are exact
for every finite double including signed zero, and dead-code
elimination by backward liveness that only removes pure
instructions. It never removes calls, stores, declarations, result
slot definitions, or arithmetic that could raise a math error,
which is why optimized and unoptimized interpreters agree on error
behavior as well as results in the differential tests. The driver
enables it by default; `--no-optimize` turns it off for comparison.

## MIR architecture

MIR sits between the IR and anything target-specific. A function is
a list of basic blocks, each ending in an explicit terminator,
with successor and predecessor edges written out. Values move
through virtual registers; locals, parameters and captures live in
named stack slots rather than registers, because slots are what
variables actually are in this language and because merges between
branches need somewhere for a value to survive. Arithmetic carries
an explicit kind (integer or floating point): almost everything
NOLL computes is a double, but comparisons produce an integer 0 or
1, and MIR keeps that visible with an explicit conversion back to
float instead of pretending comparisons return doubles. There are
no phi nodes; a value that survives a merge either dominates the
merge as a single-assignment register or lives in a slot. The MIR
validator checks metadata, block shape, call targets and arity,
register kinds by inference, and must-defined register uses over
the CFG, and the lowerer validates its own output before returning
it. `docs/mir.md` describes the representation and the reasoning
behind it in more detail.

## Liveness and interference

Liveness is computed per function with a backward worklist
dataflow over the explicit CFG: upward-exposed uses and definitions
per block, then live-in/live-out sets solved to a fixed point,
which handles loops by iteration and merges by intersection. From
the block sets, a backward scan per block gives live-before and
live-after sets per instruction. Calls contribute exactly their
argument uses and their destination definition. Slots never appear
in register liveness sets, captured variables included; parameters
are defined at entry and appear in the entry block's live-in set.

The interference graph is built from liveness by the textbook
rule: at each instruction, the defined register interferes with
every register live after it, plus a clique among registers live at
entry (the parameters). MOV instructions additionally record a
preference between source and destination as separate metadata;
a preference is not an interference edge, and the destination does
not interfere with the source even when the source is still live
after the move, which is the bias a future coalescing pass would
want. The graph is never colored by this project — it exists as an
independent consistency check for the allocator.

## Linear-scan allocation

Allocation is a classic linear scan over live intervals derived
from the liveness segments. Segments are reduced to a conservative
hull from first segment start to last segment end: a register live
in two branch arms occupies its register across the gap, which can
spill registers a path-sensitive allocator would keep, but can
never produce an overlapping assignment. Intervals are sorted by
start then virtual register id, processed per register class (the
caller-supplied pool's integer and floating registers are separate
pools), with an active list sorted by end position, expiration of
finished intervals, and a spill decision that evicts the interval
with the furthest end when no register of the class is free.
Spill slots live in their own namespace, get deterministic ids in
spill order, and are recycled to the smallest free slot once the
spilled interval's hull has passed. The allocation validator
recomputes kinds, hulls and the interference graph from scratch
and rejects missing or duplicated assignments, class mismatches,
physical register conflicts between interfering registers, and
spill slot collisions between overlapping hulls. Move preferences
from the interference graph are used for coalescing when the
source register is free at the allocation point.

## Allocation rewriting and spilling

Rewriting produces a separate allocated MIR form; virtual register
operands become physical locations (a pool register id, or a spill
slot), while immediates, local slot accesses, call targets, block
ids and locations are preserved. A spilled register is reloaded
into a temporary physical register before each use and stored back
after each definition. Temporary selection during rewriting is
liveness-aware: a pool register may only be borrowed if no register
assigned to it is live before or after the instruction, with two
safe exceptions (a spilled source may reuse the destination's own
register because an instruction reads before it writes, and a
spilled destination may reuse a source register that dies at that
instruction). If no temporary exists, rewriting fails with a
structured error rather than guessing. The allocated form has its
own validator that walks it in lockstep with the original MIR and
checks every reload precedes its uses and is not overwritten early,
every spill store immediately follows its definition into the
assigned slot, and classes and control flow are preserved.

## x86-64 target and instruction selection

The target model is System V AMD64 on Linux. Register descriptors
carry encoding, class, width, caller/callee-saved status, reserved
status (rsp and rbp), and argument indices. Abstract pool ids are
resolved to physical registers through an explicit map that is
checked for completeness, duplicates, reserved registers and class
or width mismatches; the default map assigns RCX, RSI, RDI, R8, R9,
R11, RBX, R12–R15 to integer values and XMM1–XMM15 to floats,
keeping RAX, RDX and XMM0 free for implicit uses and returns, and
keeping R10 free because ABI lowering uses it as the static-link
register.

Selection into Machine IR respects two-address forms (with a
temporary or a stack park when the destination would otherwise
destroy its second source), implicit operands (integer division
goes through rax/rdx with cqo and idiv, and a module whose other
live values occupy rax or rdx at a division is rejected rather
than clobbered), SSE2 scalar instructions for floating arithmetic,
signed setcc for integer comparisons and unsigned-style conditions
for floating comparisons (correct because MIR values are always
finite), conversions via cvttsd2si/cvtsi2sd, and logical
normalization sequences instead of raw bitwise operations. Power
has no native instruction, so it becomes an explicit helper call
to `noll_pow`. Scratch registers for sequences that need one are
chosen per instruction from pool registers that cannot hold a live
value at that point; there is no separate allocator at this stage.

## Stack frames and the SysV ABI

Frame layout is deterministic: saved rbp, then used callee-saved
registers in encoding order, then the static link slot, then local
variable slots in declaration order, then spill slots in ascending
id order, all RBP-relative, all non-overlapping, with total size
padded so rsp is 16-byte aligned in the body (total size including
the return address is 8 mod 16). The eight bytes below the saved
area that the alignment used to waste are exactly the static link
slot. The prologue is push rbp; mov rbp,rsp; push saved registers;
sub rsp, frame size. Every return path gets its own epilogue
(add rsp; pop saved reverse; pop rbp; ret) rather than a shared
exit block, and selection has already moved the result into rax or
xmm0 before it.

ABI lowering runs after frame layout. Argument classification uses
separate counters per class (integer: rdi, rsi, rdx, rcx, r8, r9;
floating: xmm0–xmm7; the rest on the stack in declaration order at
rbp+16 and up in the callee, rsp and up in the caller). Entry
moves place parameters from argument registers or stack slots into
their allocated locations, staged through the stack so parallel
moves cannot destroy a pending argument. Call sites push every
caller-saved register the caller actually uses (xmm registers are
saved into a reserved area inside the outgoing allocation, since
there is no push xmm), stage register arguments through the stack,
write stack arguments, set the static link, and align rsp to 16
bytes at the call; the return value is parked in a stack slot
across the restore pops and only then moved into its destination.
The call instruction carries the full caller-saved clobber list as
metadata. Variadic calls are rejected as unsupported: NOLL has no
variadic functions, and a real variadic call would additionally
need the vector count in al and a register save area in the callee
prologue.

Captures use that static link. The defining activation's frame
pointer is passed in r10, stored by the callee at entry into its
static link slot, and a capture access walks the lexical chain
(computed from the functions' lexical parent ids, so it always
reaches the actual defining activation, never a coincidental stack
offset) in rax, which is pushed and popped around the access. No
heap allocation is involved and lifetimes are exactly the defining
frame's lifetime, matching the interpreters: since functions are
not values, a capture can only be exercised while its defining
call is still on the stack, and the frontend rejects programs
that try to escape one.

## Machine code generation

The emitter is a two-pass encoder: instruction sizes are computed
first, function and block offsets are assigned, and only then are
displacements filled in, so forward and backward branches and
internal calls resolve without knowing final addresses. It handles
REX prefixes (after legacy prefixes, before the 0F escape),
ModRM/SIB, disp8/disp32 selection, imm8/imm32/imm64 forms, and
RIP-relative addressing for the constant pool. Encodings follow
the canonical forms the system assembler chooses for the common
cases, but no assembler is invoked. Floating constants go into a
deduplicated pool appended after the code, with the same records
used for the sign-mask constant that float negation loads; pool
entries that need 16-byte alignment (the sign mask, because XORPD
with a memory operand faults on unaligned addresses) are aligned
in pool layout. Every call and constant reference also produces a
relocation record with the displacement field offset, so a later
link stage can rebind them.

## ELF64 object generation

The ELF writer produces an ET_REL object with a fixed section
order: `.text`, `.rodata`, `.rela.text`, `.symtab`, `.strtab`,
`.shstrtab`, `.note.GNU-stack`. Headers and section headers are
serialized field by field in little-endian byte order with
overflow-checked layout; no host struct is ever written raw.
Symbols are the null symbol, section symbols, local functions
(everything except `main`, because NOLL has no export surface
beyond the entry point), the global `main` (renamed
`noll_main_entry` when linking an executable, so the C shim can own
the real `main`), and undefined helper symbols in first-mention
order. Relocations are the PC-relative forms with the standard
−4 addend convention against function symbols, the `.rodata`
section symbol for constants, and undefined symbols for helpers.
The writer validates its own output by parsing it back before
returning. See `docs/x86-backend.md` for the longer version.

## Runtime library

`runtime/noll_runtime.c` exports `noll_`-prefixed wrappers for every
builtin math function plus an ABI version constant. They are thin
libm calls, which preserves libm's behavior for NaN, infinities,
signed zero, overflow and errno. The interpreters, by contrast,
treat non-finite results and domain errors as runtime errors; that
difference is real, is documented here and in the backend notes,
and is pinned by a dedicated divergence test rather than papered
over. Native code has no error channel yet, so there is currently
no way for a generated program to report a math error the way the
interpreters do. The attribute that matters for linking is
naming: selection references `noll_pow` and friends, never the bare
libm names, so an object that needs a missing helper fails at link
or load time instead of silently binding to the system `pow`.

## Complete compilation pipeline

Putting the stages together, one driver invocation performs:
source load, lex/parse, semantic analysis, IR lowering, IR
validation, IR optimization (unless disabled), MIR lowering, MIR
validation, liveness and interference analysis, linear-scan
allocation, allocation rewriting, x86-64 instruction selection,
stack frame construction, SysV ABI lowering, machine validation,
machine-code emission, ELF object generation, and finally linking
through the system compiler with a small generated shim and
`libnollruntime.a`. Each stage is a separate module with its own
validator where that makes sense, and the driver only orchestrates
them and translates their statuses into stage-tagged diagnostics.

## Running the tests

```sh
./nob -t
make -C tests test
```

The suite is organized by layer: lexer/parser, evaluator, blocks,
booleans, if/while, functions, return, semantic analysis,
simplification, differentiation, each individual builtin, IR
lowering/validation/CFG/optimization/serialization,
differential fuzzing of the AST/IR/MIR interpreters, MIR
lowering/validation/liveness/interference/allocation/rewriting,
MIR interpreter, x86 target descriptions, instruction selection,
frame layout, ABI lowering, emitter encodings, ELF writing, the
runtime, the compiler driver CLI, and finally the native
end-to-end differential suite (`tests/test_native_diff.c`), which
compiles the corpus and 40 seeded random programs to real
executables and compares their printed results against all four
interpreters. The randomized suites take seeds from the
environment (`NOLL_NATIVE_DIFF_SEED`, `NOLL_NATIVE_DIFF_COUNT`, and
the older `NOLL_DIFF_SEED`/`NOLL_DIFF_COUNT` for the interpreter
fuzzer), default to fixed seeds, and save failing programs to
disk with the seed and iteration in the filename.

On this platform the full run is:

```
rm -rf build && ./nob -t    # exit 0, all tests passed
make -C tests test          # exit 0, all tests passed
```

including `compiler driver tests passed`,
`native randomized differential tests passed (seed=987654321 count=40)`,
`native differential tests passed`, `x86 elf tests passed` and
`noll runtime tests passed`. Native execution tests are guarded to
x86_64 Linux and are skipped elsewhere; everything else runs
anywhere the C11 toolchain does.

## Repository structure

The `include/` directory holds the public headers, one per module,
including the backend headers (`x86_target.h`, `x86_mir.h`,
`x86_select.h`, `x86_frame.h`, `x86_abi.h`, `x86_emit.h`,
`x86_elf.h`), the runtime header, and the driver header. `src/`
holds the implementations in roughly pipeline order: lexer,
parser, AST, evaluator, semantic analysis, symbolic
simplification and differentiation, IR and its passes, MIR and its
analyses, the x86 backend, the driver, the REPL, and `main.c`,
which dispatches to the driver when arguments are present and to
the REPL otherwise. The runtime library is deliberately separate
in `runtime/` with its own Makefile, because it is linked into
user programs and should not depend on compiler internals.
`tests/` contains one test binary per module plus the
differential and driver suites, and its Makefile is an
alternative way to build them. `std/` holds the noll-written
standard library (`memory.noll`, `string.noll`, `vec.noll`),
imported with `import "std/memory.noll";` and similar paths, and
`examples/` holds runnable programs for each feature area
(pointers, arrays, structs, enums/unions, function pointers,
strings, `alloc` arenas, imports, and `Result`/`?`). `docs/` contains the IR
specification, the IR binary format description, the MIR design
notes, and the x86 backend notes. `examples/main.noll` is a small
program that compiles and runs as shown there. `vendor/` contains
the vendored linenoise used by the REPL.

## Platform support

The interpreters, analyses and object writer are portable C11 and
run anywhere the toolchain does. The native backend targets
x86-64 Linux with the System V AMD64 ABI and ELF64, and the
machine-code execution tests are guarded accordingly. Linking
native executables uses the system C compiler and `ar`, so a
working binutils/libc toolchain is required for that part. There
is no Windows, macOS, ARM, or freestanding support in 1.1.0, and
the emitted code does not use the red zone, so it is safe to call
from ordinary System V code.

## Known limitations and semantic differences

Native execution propagates IEEE values where the interpreters
report errors: division by zero, `sqrt` of a negative number,
`pow` domain errors and overflow produce `inf` or `NaN` in native
code and runtime errors in the interpreters. The differential
suite asserts exactly this divergence for the division case
instead of treating it as agreement. Signed zero follows IEEE
rules in native code (`sin(-0)` is `-0`), and the interpreters'
algebraic simplifications deliberately avoid identities that would
change it.

Closures cannot escape: a nested function that captures
variables is not a value and cannot be stored or returned --
only top-level (and block-level) functions can be used as
values, as plain code addresses through function pointers.
Calling through a null function pointer is undefined behavior.
Within that restriction captures are correct in native code via
the static link described above, including owner mutations after
the nested function was defined, sibling sharing, deep nesting,
recursive nested functions, and independent environments across
calls of the same outer function.

A few representation choices differ from C and are worth
knowing about. `bool` fields and bool array elements are
word-sized in NOLL storage (one byte in C), so a struct
containing `bool` fields must not be passed to C yet.
`[char; N]` arrays use the same word-slot stride as every
other array inside noll-owned storage, so they are not C byte
arrays; string pointers, by contrast, are byte-exact
everywhere. Indexing is unchecked, and dereferencing a
dangling pointer is undefined behavior in native code (the
interpreters report some of these cases as runtime errors
instead).

Imports splice files into one scope by default. An aliased import
(`import "path" as ns;`) prefixes that file's top-level names with
`ns.`, and `pub` on a declaration makes it visible to importers
while unprefixed declarations stay private to the aliased module.
Cyclic imports are rejected either way.

The allocator's interval hull is conservative and can spill more
than a path-sensitive allocator would. Rewriting can fail with
`NO_TEMP_REGISTER` when a pool is too small to stage the operands
of one instruction. Frames are limited to a signed 32-bit
immediate for the prologue subtraction. Variadic NOLL functions do
not exist and calls to unknown variadic symbols are rejected.
The emitter supports exactly the instruction forms the selector
and ABI lowering produce; anything else is a structured error, not
an approximation. There is no ELF executable writer and no custom
linker: final linking is delegated to the system compiler, and the
driver's generated shim is what prints the program's result.

## Future directions

The remaining large items are generic types (see
`docs/roadmap.md`), a full SSA/mem2reg reconstruction once
the typed rules are stable, namespace and visibility rules
for imports, more of the standard library in NOLL (collections
beyond `IntVec`/`StrBuf`), an ELF executable writer to drop
the external linker dependency, and a runtime error channel
so native error behavior can match the interpreters. None of those are started yet.

## Documentation

- `docs/ir-spec.md` — the IR, its opcodes, result slot, captures
  and validation rules.
- `docs/ir-format.md` — the versioned binary IR serialization.
- `docs/mir.md` — MIR, liveness, interference, allocation and
  rewriting.
- `docs/x86-backend.md` — target model, selection, frames, ABI,
  emitter, ELF writer, runtime and driver.
- `CONTRIBUTING.md` — how to build and test.

## License

NOLL is distributed under the BSD 2-Clause License. See `LICENSE`
for the full text. The runtime library is part of the same
distribution and carries the same license.

[NOLL website](https://symlang.pages.dev/)
