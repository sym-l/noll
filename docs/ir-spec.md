# The NOLL intermediate representation

The IR is what the AST gets lowered into before anything else touches a
program. It is deliberately boring: a module is a list of functions, a
function is a flat list of instructions, and every value that crosses an
instruction boundary lives in a numbered temporary. There is no SSA form,
no phi nodes, no graph types hiding in the representation. The printer
shows exactly what the interpreter sees, which is why most of what
follows can be checked by reading `src/ir_lower.c` next to any example.

A module is built by the lowerer in declaration order, with the
synthetic `main` function first. Each function has a unique integer id,
assigned from a single counter as the lowerer encounters declarations
(including nested ones), a debug name, parameter names alongside a
parallel array of parameter variable ids, capture descriptors, and the
instruction array. The name is never used to find a function at runtime
(user calls carry the target's id; only the entry point is found by the
name `main`), and duplicate names with different ids are perfectly fine.
A `lexical_parent_id` records which function textually encloses a
declaration, or `-1` for `main`. It is descriptive metadata: the
interpreter does not walk it to find captured variables, it walks the
live frame stack instead.

Ids come in four separate namespaces. Function ids are module-wide.
Variable ids, temporary ids, and label ids are per function. The lowerer
allocates variable ids in the order bindings are created, which means
parameters first, then locals and captures in the order they are
encountered while lowering a body. Because each function restarts its
own counters, the same numeric id in two different functions has nothing
to do with the other one. Hand-built IR may use sparse ids; the
validator and interpreter compress them rather than allocate arrays
sized by the largest id.

Temporary `%0` needs a paragraph of its own. It is the result slot: a
mutable temporary that holds the value of the last value-producing
statement. The lowerer initializes it to zero at function entry, resets
it to zero at every block entry, and implicit returns return it. Plain
expression statements and assignments copy their value into it with
`mov`; `let` declarations and function declarations deliberately do
not, matching the evaluator's block-result rules (a block that ends in
a `let` has result 0, and so does an empty block). Explicit `return`
instructions carry their own source temporary and ignore the slot
entirely. Everything else is written once per definition, but nobody
should build a consumer that assumes single assignment for `%0` beyond
that.

`CONST` writes its constant into its destination and cannot fail;
since the typed increment it may instead write an `i64` constant
when its integer-kind flag is set (the double field then mirrors
the integer value). `CAST` converts its source temp to the
destination kind recorded in its flags (integer-to-double or
double-to-integer truncation); the checker guarantees the
conversion is the one the program wrote with `to_i64`/`to_f64`. `MOV` copies one temp into another, also without failure.
`LOAD` reads a variable binding into a temp and `STORE` writes a temp
into an existing binding; both carry the binding's variable id plus a
debug name, and both fail with an undefined-variable error if the
binding is not defined on the executed path. `DECLARE` is the third
variable instruction and the one that creates bindings: `let x = e`
lowers the initializer first (so a shadowed initializer reads the outer
binding) and then declares a fresh id in the current scope, while a
second `let` of the same name in the same scope reuses the existing id
and lowers to `STORE`. Keeping `DECLARE` distinct from `STORE` matters:
it is what lets the validator reject duplicate or undeclared bindings
instead of discovering them halfway through execution. `UNARY` covers
negation and logical not; unary plus is lowered away entirely. `BINARY`
covers the arithmetic operators, comparisons, and the logical
operators, with `double` arithmetic throughout. Division by zero is a
runtime error rather than an infinite result, and so is any operation
whose result would be non-finite, including `pow` domain and range
errors. Comparisons and logical operators normalize to `1.0` or `0.0`
and cannot fail. Values are always finite by construction, which is
also why the truthiness rule is simply "nonzero is true", with negative
zero counting as false, exactly as in the AST evaluator.

Control flow is labels and two jumps. `LABEL` is a no-op marker that
execution falls through. `JUMP` transfers unconditionally. `BRANCH`
transfers when its source temp is nonzero and falls through otherwise;
there is deliberately no branch-if-false opcode, because the lowerer
can swap the targets. The lowerer allocates label ids in a fixed order
(then/else/end for `if`, condition/body/exit for `while`), and a
`while` body is lowered like any other block, so loop-local
declarations are re-declared on every iteration in IR terms, even
though they share one static variable id. Logical `&&` and `||` are
also lowered with branches rather than as bare `BINARY` instructions:
if the left side decides the outcome, the right side is never
evaluated and the result temp is written directly from the
short-circuit label. That is how `false && (1 / 0)` stays a `0` instead
of an error.

`CALL` evaluates its argument temps first, left to right, and then
dispatches in one of two disjoint ways. A non-negative `function_id`
is a user call: the interpreter looks the function up by id, checks the
argument count against its parameter list, binds each parameter id in a
fresh frame, and runs it. Builtin calls carry `function_id == -1` and
dispatch by name instead. The builtin set is the evaluator's set — the
single-argument math functions plus two-argument `pow` — and the
split is decided at lowering time, which is why a user function named
`sin` never actually shadows the builtin. Recursion is nothing special
here: a recursive call is a user call to the function's own id made
from a fresh frame, and the interpreter caps that nesting at 256 calls
so runaway recursion is a clean error rather than a stack overflow.
Every instruction in every frame also counts against a total budget of
one million executed instructions per interpretation, which is what
turns `while (true) {}` into a `LOOP_LIMIT` error instead of a hang.

`RETURN` is unremarkable once the result slot is understood: it carries
its own source temp back to the caller and stops the current frame,
whether it sits in a nested block, a branch, or a loop body. It never
touches `%0`; the implicit return the lowerer appends at the end of
every function does, and is simply unreachable when an explicit return
already ended the path.

Closures are the one place where the representation had to grow
up. When a nested function references a variable owned by an enclosing
function, the lowerer does not copy anything. It allocates a capture
local id in the nested function and records a descriptor saying which
owning function's variable id that local id aliases. Captures are
flattened at lowering time, so a three-level nest points straight at
the grandparent that owns the binding. At runtime the interpreter keeps
frames in a stack, and resolving a capture walks that stack to the
nearest frame of the owning function and uses its slot directly. That
means captured variables are shared cells: two closures created in one
outer invocation see each other's writes, and a second invocation of
the outer function gets a fresh cell. The honest limitation is that
functions are not values anywhere in this language — they cannot be
stored, passed, or returned — so a closure is only reachable while its
defining frame is still on the stack. Calling a nested function after
its defining call has returned finds no frame and fails with an
undefined-variable error. That matches what the source language can
actually express.

Errors come in three separate vocabularies. The lowerer reports
`INVALID_AST` for nodes it cannot resolve (free variables, unknown
functions, bad literals) and frees the partial module. The validator
checks module and function metadata, result-slot initialization (the
first instruction must be `%0 = const 0`), required operands per
opcode, call targets, label uniqueness, and control-flow termination,
and then runs definite-assignment analyses over the CFG for both temps
and variables. The must-defined part matters: a temp or variable
defined on only one branch is not defined after the merge, and uses
there are rejected. The interpreter assumes all of that already held —
`ir_interpret` validates first and maps any failure to `INVALID_IR`
without executing a single instruction — and adds the runtime failures
proper: undefined variables, undefined functions, wrong argument
counts, division by zero and other math errors, loop and recursion
limits. Source locations ride along the whole way: parser tokens carry
line and column into AST nodes, the lowerer stamps them onto emitted
instructions, and the validator and interpreter diagnostics report
function and instruction indices plus locations. Nodes built by hand
simply carry location zero.

The optimizer works on a deep copy and validates the result before
handing it back, so the input module is never touched and a failed
optimization cannot corrupt anything. Its passes run in a fixed order
and most of them are deliberately conservative. Unreachable
instructions go first. Constant folding and propagation then only track
values inside a single basic block — the state resets at every label
and after every jump — which is weaker than a full dataflow analysis
but impossible to get wrong across merges. Copy propagation follows
the same reset discipline and invalidates entries when a temp is
redefined. Algebraic simplification applies only identities that are
exact for every finite double, including signed zero: subtracting zero,
multiplying by one, dividing by one. Adding zero and multiplying by
zero are deliberately not rewritten for unknown operands, because that
would change `-0.0` into `0.0`. Dead-code elimination uses a backward
liveness pass and removes only pure instructions (`CONST`, `MOV`,
`UNARY`, comparisons and logicals) whose results are unused; it never
touches calls, stores, declarations, variable definitions the result
slot, or arithmetic that could raise a math error. That conservatism
is intentional — the test suite compares optimized output against the
original interpreter result, including errors, over generated programs.

A small example may make the shape of things clearer than more prose.
For `{ let x = 10; let y = 20; let z = x + y * 2; z }` the lowerer
produces a `main` whose first two instructions initialize and then
reset the result slot, followed by the three declarations and the
final load-and-move that gives the block its value:

```text
function main#0():
    %0 = const 0
    %0 = const 0
    %1 = const 10
    declare x#0, %1
    %2 = const 20
    declare y#1, %2
    %3 = load x#0
    %4 = load y#1
    %5 = const 2
    %6 = * %4, %5
    %7 = + %3, %6
    declare z#2, %7
    %8 = load z#2
    %0 = mov %8
    return %0
```

Shadowing is where the variable ids earn their keep. In
`{ let x = 1; { let x = 2 }; x }` the inner declaration is a different
binding with the next id, the inner block leaves the outer slot
untouched, and the final load reads the outer id again — both engines
return `1`. Assigning from the inner block without a new declaration
resolves to the same outer id and updates it, again in both engines.
Function declarations follow the same idea with function ids: when a
block is entered, its direct function declarations are registered
before any statement in the block is lowered. That is what makes
mutual recursion and calls before a declaration work, and it is also
true in the AST evaluator and semantic analyzer, so all three agree.
The cost is that a call between two declarations of the same name in
one block resolves to the later one everywhere; sequential visibility
would behave differently there, and the hoisted behavior was kept
because mutual recursion depends on it.

There are a few places where the implementation is less tidy than the
story above, and they are worth stating plainly. Debug names on
load/store/call instructions are required to be present by the
validator, but nothing checks that a name matches the binding its id
denotes. Zero-initialized fields in hand-built IR are meaningful values
— an id of `0` is the result slot or `main`, not "unset" — so manual
IR must set unused fields to `-1` the way the lowerer does. The
interpreter finds its entry point by the name `main` rather than by
id, which is the single remaining name-based lookup. A single top-level
`let` as a whole program returns `0` through the IR, following the
block-result rules, even though the AST evaluator's statement API
reports the initializer value; the REPL never showed that value anyway.
Unreachable instructions are tolerated by the validator and skipped by
its definite-assignment checks, which is how the implicit return
after an explicit one survives. The optimizer will not propagate a
constant defined in a loop header into the loop body, and it will not
remove a store to a variable nobody reads, because in this IR a store
is observable. Locations through lowering are best-effort: an
instruction emitted after lowering sub-expressions can carry the most
recent node's location instead of its own statement's. None of these
are accidents of the prose; they are the current behavior, and the
differential tests in `tests/test_differential.c` exist largely to
keep the AST evaluator, the IR interpreter, and the optimized IR
honest about the cases the language can actually express.
