# MIR in NOLL

MIR sits between the existing IR and any future machine-specific
lowering. The IR is a good description of what a program means, but it
is not shaped like code a backend wants to consume: control flow is
implicit in the order of a flat instruction list, labels and jumps do
the work that basic blocks usually do, variables are identified by
numbers that only the lowerer understands, and every value is an
untyped double. MIR keeps the program's meaning and changes only the
shape. A MIR function is a list of basic blocks, each block ends in one
explicit terminator, and every block records its successors and
predecessors instead of leaving them to be rediscovered by the next
pass. Values move through virtual registers, named locals live in
explicit stack slots, and arithmetic says whether it is integer or
floating point. There is no register allocation, no machine instruction
selection and no target anywhere in the representation yet; those are
later problems, and MIR is the form in which they will be solved.

The lowering from IR to MIR starts from the basic blocks the IR
already has. It runs the IR validator first, builds the same blocks
with the CFG code, and then converts one block at a time. Labels
disappear because the block they named is now the block itself, and
jumps and branches point at block numbers instead of label numbers. A
block that fell through in the IR gets an explicit jump to the next
block in MIR, since every MIR block has to state how execution leaves
it. The successor and predecessor lists are written out from the
terminators, and reachability and immediate dominators are copied from
the CFG analysis rather than recomputed, because the block structure is
identical. Execution order within a block does not change, and the IR
module handed to the lowerer is never modified.

Virtual registers are where the single-assignment discipline that the
IR only mostly followed becomes explicit. Each IR temporary keeps one
virtual register for its whole lifetime, so most registers are written
once in practice, but temporary zero, the result slot, is rewritten
constantly and short-circuit lowering defines its result temporary on
several mutually exclusive paths; keeping one register per temporary
is what makes both of those cases defined on every path that reads
them. The exception inside the exception is a comparison: its integer
result gets a fresh register at the definition site, and the float
conversion that follows becomes the temporary's register from then on.
That works because the result slot is initialized at entry and is
therefore defined on every path that reads it. Parameters get the
first registers of the function, numbered from zero, and temp
conversions added during lowering take the next free numbers, so the
same IR always lowers to the same MIR. Hand-written MIR is not
required to use dense numbering; the validator compresses register ids
before its analyses rather than allocating arrays sized by the largest
id, just as the IR validator does.

Locals are slots, not registers. Each distinct variable in a function,
whether it is a parameter, a declared local or a captured variable,
gets one slot, and loads and stores name the slot. The slot keeps the
variable's debug name and the variable id it came from, and for now the
slot id is exactly that variable id, which keeps the conversion simple
and makes the mapping from IR variables to MIR slots readable in dumps.
Function entry stores each parameter register into its slot before any
original instruction runs, so the rest of the body sees parameters
through the same load and store instructions as every other local.
There are no phi nodes. A value that has to survive a merge between
branches does so either because it is single-assignment and defined
before the branch, or because it lives in a slot, which is how the
source language's variables behaved in the IR as well.

Almost everything NOLL computes is a double, and MIR lowering reflects
that honestly: constants, arithmetic, loads, stores and call results
are all floating point. Integer kinds exist in the representation
because a backend will want them, and because one place in the lowering
genuinely produces an integer. Comparisons yield integer zero or one,
so a NOLL comparison becomes a floating point comparison instruction
whose integer result is immediately converted back to float with an
explicit conversion before anything observes it as a NOLL value. That
extra instruction looks redundant until a register allocator or an
instruction selector sits behind MIR, at which point knowing that the
comparison produced an integer is exactly the information those passes
need. The explicit conversion operations also cover float-to-int, even
though the current lowering never emits it; it is there so the
operation set is complete for the next stage rather than added
awkwardly later. Logical and, logical or, negation and logical not
stay floating point, matching the values the evaluator produces.
Division and power keep their error behavior at the IR level; MIR
records the operation and its kind, and what a zero divisor means is
still a question for the eventual backend, not something lowering
settles by rewriting.

Calls keep the distinction the IR introduced. A user call carries the
callee's function id, and the validator checks that the id exists and
that the argument count matches the callee's parameter list, with
argument kinds checked against the parameter declarations. A builtin
call carries no id and is dispatched by name, with arity checked
against the known builtin set. Function ids and names are copied from
the IR unchanged, including duplicate names with different ids, and
the lexical parent id of nested functions is preserved as metadata.
Recursion needs no special case: it is an ordinary call to the
function's own id from a fresh activation, exactly as in the IR
interpreter.

Closures deserve a careful paragraph because MIR could easily have
changed their meaning by accident. In the IR a capture is a shared
reference to a slot in an enclosing frame, resolved at runtime to the
nearest live frame of the owning function, and it works only while that
frame is still on the call stack. MIR preserves that mechanism rather
than improving it. A capture becomes a descriptor naming the local
slot in the capturing function and the owning function and variable it
aliases, flattened by the IR lowerer long before MIR sees it. No heap
object is created, no frame lifetime is extended, and a nested function
called after its defining call has returned is still an error in
waiting, not a supported case that happens to work. The native backend
resolves the same descriptors with a static link instead of a frame
walk: every activation stores the frame pointer of its lexical parent
in a dedicated slot below its saved registers, callers pass that
pointer in r10 when they call a nested function, and a capture access
follows the chain of static links, computed from the lexical parent
ids, until it reaches the owning activation and then reads or writes
the variable at its frame offset. The lifetime rule is unchanged,
because the chain only ever points at activations that are still on
the call stack.

The MIR validator is stricter than the lowering needs it to be,
because hand-written or later-generated MIR cannot rely on the lowerer
having been careful. It checks function metadata, duplicate ids,
parameters, slots and captures, then the block structure itself:
blocks are numbered in order, each block is non-empty and ends with
exactly one terminator, branch and jump targets exist, and the
successor and predecessor lists agree with the terminators. Operand
checks follow, including call targets and arity, and finally a
register analysis assigns a kind to every register and requires that
every use be defined on all paths reaching it, computed with a
must-defined analysis over the explicit CFG. A register defined on
only one side of a branch is not defined after the merge. Unreachable
blocks are retained, as they are in the IR, and their uses are not
checked, which is what allows the implicit return after an explicit
one to survive lowering. The lowerer validates its own output before
returning it, so a lowering bug surfaces as a lowering failure instead
of as invalid MIR handed to the next stage.

Liveness analysis sits on top of the validator and treats registers
the way the eventual allocator will need them treated. For each block
it records the upward-exposed uses, meaning registers read before
anything in the block writes them, and the full set of registers the
block defines. Live-in and live-out then come from the familiar
backward equations, solved with a worklist that starts from the exit
blocks and walks predecessors whenever a set grows, which handles
loops and back-edges by simply iterating to a fixed point. A call
contributes exactly the registers it mentions: its arguments are uses
and its destination is a definition, nothing more, because argument
values already live in registers by the time the call executes.
Slots do not appear in these sets at all, captured variables included,
since slot contents live in stack storage rather than registers;
parameter registers are the one special case, defined at function
entry before the first instruction, so a parameter that is still
needed appears in the entry block's live-in set. From the block
results a backward scan of each block gives live-before and
live-after sets per instruction, and those in turn are summarized per
register as a first definition position, a last use position, and a
list of live segments in the linearized instruction numbering. The
segments are deliberately kept per block and not merged across block
boundaries, because control flow can make a register live, then dead
along one path, then live again along another, and a single interval
would hide exactly the holes an allocator needs to know about.
Unreachable blocks keep their syntactic use and def sets, which are
still useful information about the code as written, but their live
sets stay empty, matching how the validator already declines to check
uses there. Every set is emitted sorted, so analyzing the same module
twice gives byte-for-byte the same answer.

The interference graph is built directly from those liveness sets
and is the shape a register allocator will eventually color. Each
virtual register is a node, slots never become nodes, and an
undirected edge joins two registers exactly when one of them is
defined at a point where the other is still live afterwards. That
single rule, applied at every instruction in every reachable block,
covers the interesting cases without special-casing them: a register
defined in both arms of a branch interferes with whatever was live
across the branch on each arm separately, loop-carried registers
interfere with everything live at their back-edge definitions, and a
dead definition still interferes with the registers that were live
when it was computed, because it occupies a register at that point
even if nothing reads it later. Parameters need one extra rule,
since they have no defining instruction: the registers live at
function entry are all live together, so they form a clique. MOV
instructions get the usual bias in favor of a future coalescing pass.
A move records a preference between its source and destination
registers instead of an edge, and the destination does not interfere
with the source even when the source is still live after the move,
while every other register live after the move does interfere as
usual. Preferences are deduplicated and kept as separate metadata on
the graph; nothing coalesces them yet. Edges are normalized, sorted
and deduplicated during construction, neighbor lists come out in
register order, and unreachable blocks contribute nodes but no edges,
since their liveness sets are empty by design. The result is a
deterministic graph per function: building it twice from the same
module gives the same nodes, the same edges in the same order, and
the same move preferences.

Register allocation is a linear scan over those liveness segments,
run separately for each register class, where the class of a register
is simply its value kind and the pool of physical registers is handed
in by the caller as abstract ids with their kinds attached. MIR
modules carry no target register names anywhere, and nothing in the
allocator knows or cares what a physical register will eventually
mean. Each register's segments are first reduced to a single interval
spanning from its first segment to the end of its last one. That hull
is conservative: a register live in two branch arms with a gap
between them still occupies its register across the gap, which can
spill registers that a path-sensitive analysis would have kept, but
it can never assign conflicting registers, and the alternative of
tracking disjoint segments through the scan is complexity the current
allocator does not need. Intervals are processed in start order with
the register id as tie-breaker, an active list holds the intervals
that overlap the current point, and expired intervals hand their
registers back to the pool in pool order. When no register of the
right class is free, the interval with the furthest end among the
active set and the current interval is spilled; spilling an active
interval frees its register for the new one, and spilling the current
interval leaves the active set untouched. Spill slots live in their
own namespace, separate from MIR's local variable slots, get
deterministic ids in the order spills happen, and are returned to a
free list once the spilled interval's hull has passed, always reusing
the smallest available slot, so two spilled registers whose hulls
overlap never share a slot. The allocator only computes this
metadata and never rewrites an instruction; inserting the loads and
stores that real spilling needs is a later step. Its output can be
checked independently afterward: the allocation validator recomputes
kinds, hulls and the interference graph from scratch and rejects any
assignment where a defined register is missing or duplicated, where
kinds and pool classes disagree, where hulls or graph edges conflict
on a shared physical register, or where overlapping spilled hulls
share a slot.

Applying an allocation produces a second, allocated representation
rather than overwriting the MIR in place, because the virtual
registers are still the form every analysis speaks about. Each
operand in the allocated form says explicitly where its value lives:
a physical register id from the caller's pool, a spill slot in the
allocator's own namespace, or an immediate constant, and every operand
also remembers which virtual register it came from and what kind of
value it holds. Instructions whose virtual registers stayed in
registers are rewritten operand by operand to the assigned physical
registers, preserving locations, slot ids for local loads and stores,
call targets and arguments, branch targets, and the block structure
itself, successors and predecessors included. Spilled registers are
the interesting half. Before an instruction that reads a spilled
register, a reload copies its slot into a temporary physical register
of the matching class, and the instruction then reads the temporary;
after an instruction that defines a spilled register, a spill store
copies the temporary it defined into the slot. The same spilled
register read twice by one instruction gets one reload and shares the
temporary, and a spilled destination may reuse the temporary of its
first spilled source, since an instruction reads its operands before
it writes its result. Temporary selection is the safety-critical
part: a physical register may only be borrowed if no register
assigned to it is live before or after the instruction being
rewritten, so a scratch can never overwrite a value that is still
needed, and if the pool has no such register for some instruction the
rewrite fails instead of guessing. The destination of an instruction
is allowed one extra freedom that sources are not: overwriting a
register whose value dies at that very instruction is safe, because
the reads already happened. The allocated form is validated against
the original module, the pool and the allocation together, by
walking the filtered instruction sequence of each block in lockstep
with the original and checking that every reload precedes its uses
and has not been overwritten since, every spill store immediately
follows the definition it belongs to and names the assigned slot,
every physical operand belongs to the pool with the matching class,
and control flow, calls and returns still match the source module.

The limitations are worth stating plainly. The MIR interpreter
executes validated MIR directly, with the same instruction and call
depth limits as the IR interpreter, and the linear scan allocator
computes assignments and spill slots which the rewrite pass then
applies to produce an allocated representation, but neither of them
emits machine code. All values the lowering produces are
floating point except the transient integer result of a comparison.
Slot ids equal variable ids, which is simple but ties the MIR slot
namespace to the IR's; a future stage that wants denser slots can
renumber because nothing else depends on the equality except the
validator's param and capture checks, which use the same convention.
Locations are copied from IR instructions where available, with the
same best-effort caveats as IR lowering itself. And MIR has no binary
serialization of its own. The IR format from the previous task remains
the persisted form; MIR is a compile-time representation produced from
it, and if it ever needs to be stored, that will be a new format
version decision rather than an accident of struct layout.
