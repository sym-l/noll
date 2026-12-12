# NOLL x86-64 backend

The backend is a target model, a machine IR, instruction selection,
stack frame layout, System V ABI lowering, and a machine-code
emitter that writes real instruction bytes into a code buffer with
relocations and a constant pool, an ELF64 relocatable object writer,
and a small runtime library for the math helpers. There is no linker
stage yet, so the object file is the final product of this chain
rather than a linked executable. The target is x86-64 System V AMD64 on Linux ELF, and the
register descriptions carry the calling-convention facts that later
stages need: argument register order for integer and xmm classes,
which registers the caller saves, which ones a function must preserve
for its caller, and which registers the frame machinery owns outright.
Rsp and rbp are reserved in the allocatable pool; rbp becomes the
frame pointer, and rsp is never assigned to a
value by the allocator.

Abstract allocation pool ids and physical registers are kept apart
on purpose. A caller describes a pool of abstract registers with
kinds, provides a map from those ids to x86 registers, and the
resolver produces a concrete pool whose ids are the x86 register
enum values, ready to hand to the existing allocator and rewrite
passes. The map is checked strictly: every abstract id needs exactly
one mapping, no two abstracts may share a physical register, reserved
registers are refused, and the physical class and width must match
the abstract kind, so an integer value can never land in an xmm
register through a configuration mistake. A default map exists for
the common case and assigns integer values to rcx, rsi, rdi, r8 to
r11, rbx and r12 to r15, and floating values to xmm1 through xmm15.
Rax, rdx and xmm0 are left out of the default map because selection
uses them implicitly for division and returns, and keeping them out
of the allocator's hands by default means the common case never has
to negotiate with implicit operands. Custom maps may include them;
selection then checks for conflicts explicitly and refuses rather
than clobbering.

Machine IR is a separate representation from both MIR and allocated
MIR, because the two-address nature of x86 instructions, implicit
operands like the rax/rdx pair for division, and RBP-relative memory
operands simply do not fit the allocated operand shape. Each operand
names a physical register with a width, an immediate, a memory
location with a base register, scale, displacement and the identity
of the stack slot it came from, or a block label. Instructions carry
their source locations and the virtual register and allocated opcode
they were selected from, so a machine instruction can always be traced
back through the pipeline. The validator checks block structure and
terminators, successor and predecessor consistency, operand widths
and classes, branch targets, and the basic shape of calls, and the
selection pass validates its own output before returning it.

Selection itself is mostly mechanical once the allocated operands
are in hand, with three places that need real care. First, x86
arithmetic is two-address: the destination is also the first source,
so a move into the destination comes first, and when that move would
destroy the second source because all three happen to share a
register assignment, selection saves the second source into a scratch
register, or exchanges destination and first source when the first
source dies at this instruction, which leaves the exchanged register
holding exactly the second source's value. Second, division is not a
single instruction with free operands: the dividend must be in rax,
the sign extension in rdx via cqo, and the divisor must be in neither,
so selection moves operands into place and refuses the whole module
if rax or rdx holds an unrelated live value, rather than silently
destroying it. Third, comparisons produce 0 or 1, not flags alone:
cmp or ucomisd sets flags, a setcc writes the low byte of a zeroed
register, and movzx widens it, with signed setcc for integer compares
and the unsigned-style conditions for floating compares, which are
correct because MIR values are always finite by construction.
Logical and, or and not are normalized the same way, since MIR
semantics are value-based rather than bitwise. Floating arithmetic
uses the scalar SSE2 forms, conversions use cvttsd2si and cvtsi2sd,
and pow has no native instruction at all, so it becomes an explicit
helper call named pow whose argument and result register moves are
left to the ABI lowering stage; nothing in the machine IR pretends
otherwise. Constant floats are carried as immediate operands for now;
materializing them from a constant pool is an encoding-stage concern.
Calls likewise carry their target, their argument operands and their
result register as metadata only. Moving arguments into the System V
argument registers and reading results back out of rax or xmm0 is
deliberately not done here.

Stack frames are laid out per machine function after selection, and
the layout is deliberately plain: rbp points at the saved rbp, saved
callee-saved registers sit below it in encoding order, and local
variable slots, then spill slots in ascending id order, then any
temporary slots follow below them, each at its own alignment with a
unique negative offset and no overlap. Spill slots keep the identity
the allocator gave them, so a reload in the machine code can be
traced back to the virtual register it materializes. Frame size is
padded so that rsp is sixteen-byte aligned at call sites, counting
the return address the caller pushed, the saved rbp, the saved
registers, and the local area; the red zone is not used. The
prologue is explicit machine instructions at the head of the entry
block: push rbp, move rbp to rsp, push each used callee-saved
register once, and subtract the local area from rsp when there is
one. Every return path gets its own equivalent epilogue immediately
before the ret rather than sharing a common exit block, which keeps
each return's context obvious: add the local area back to rsp, pop
the saved registers in reverse order, and pop rbp. Selection has
already moved the return value into rax or xmm0 before the epilogue,
so restoring registers cannot disturb the result, including when the
value happened to live in a callee-saved register. Frame sizes that
do not fit the immediate form of the prologue subtraction are refused
instead of being approximated. A frame validator rechecks the whole
arrangement from scratch: offsets are unique, aligned, in bounds and
below the saved area, the total size keeps the alignment promise,
the prologue and every epilogue match the recorded layout exactly,
and every RBP-relative operand names a slot the layout assigned.

ABI lowering runs after frame layout and turns each abstract call
into the explicit sequence the System V rules require. Argument
classification keeps separate counters per class: integer arguments
consume rdi, rsi, rdx, rcx, r8 and r9 in order, floating arguments
consume xmm0 through xmm7, and anything beyond that goes on the
stack in declaration order, at rbp+16 and upward in the callee and
at rsp and upward in the caller. The callee side is a short series
of moves at the head of the entry block, after the prologue, placing
each parameter from its argument register or its stack slot into the
location the allocator chose. The caller side first pushes every
caller-saved register the caller function actually uses, because the
callee is entitled to destroy all of them; gp registers go on the
stack directly, while xmm registers are saved into a reserved area
inside the outgoing allocation, since there is no push instruction
for them. Register arguments are then staged through the stack,
integer values by pushes and floating values by stores into the
reserved area, so that writing one argument register can never
destroy a value a later argument still needs to read; stack
arguments are written into the outgoing area before any register is
overwritten, and the staged register arguments are popped or loaded
into place in reverse order. The outgoing allocation is padded so
rsp is sixteen-byte aligned at the call instruction, and the actual
call instruction carries metadata listing every caller-saved
register it clobbers. After the call, the return register is parked
in a stack slot below the outgoing area, the preserved registers
are restored, and only then is the result moved into its allocated
destination, so restoring rax or xmm0 can never lose the result.
Variadic functions are not part of NOLL, and calls to unknown symbols
are rejected as unsupported rather than being given invented
conventions, since a real variadic call would additionally need the
vector register count in al and the register save area in the
callee prologue. The ABI validator regenerates the expected entry
moves and call sequences from the same rules and compares them
instruction by instruction, and it simulates the stack pointer
depth to check alignment at every call.

The emitter encodes the validated machine IR into bytes with a
two-pass layout: instruction sizes are fixed first, function and
block offsets are assigned, and only then are displacements filled
in, so forward and backward branches as well as internal calls get
correct relative offsets without assuming final addresses. Floating
constants that cannot be immediates live in a small constant pool
appended after the code, referenced RIP-relative, with the sign-mask
constant used by float negation pooled the same way. Relocation
records are emitted for every call and constant reference with an
explicit type and the offset of the displacement field, including
internal calls, so a future link stage could rebind them without
re-reading the code. Encodings follow the canonical forms a system
assembler would choose for the register-register cases, extended
registers get their REX bits, memory operands use disp8 when the
offset fits and disp32 otherwise, and immediates use the sign-extended
imm8 form when they fit. Anything the emitter cannot encode exactly
is refused with a structured error instead of being approximated.

The ELF writer turns an emitted module into a relocatable object
with a fixed section order: .text holding the machine code exactly
as emitted, .rodata holding the constant pool as eight-byte doubles,
.rela.text with one entry per relocation the emitter recorded,
.symtab, .strtab, .shstrtab, and an empty .note.GNU-stack marking
the object as not requiring an executable stack. Section headers and
the ELF header are serialized field by field in little-endian order
with explicit widths, never by dumping host structs, and every offset
and size computation is overflow-checked before a byte is written.
Symbols are laid out deterministically: the null symbol, section
symbols for .text and .rodata, local function symbols, then the
global main symbol, then undefined external helpers in the order
relocations first mention them. Nested NOLL functions are local
symbols because the language has no export surface beyond the main
entry point. Relocations keep the PC-relative convention the
emitter already used: internal calls resolve against the target
function symbol with a -4 addend, external helper calls take the
PLT32 form against the undefined symbol, and constant references
take PC32 against the .rodata section symbol with an addend of the
entry offset minus four. A validator parses the finished object
back and checks the header, section bounds and alignment, symbol
and string table linkages, relocation symbol indices and offsets,
so a malformed layout is caught inside the writer rather than by
the next tool that reads the file. In practice the objects link
cleanly with the system linker and the functions can be called
through their SysV entry points.

The runtime library lives apart from the compiler in its own small
source file and static archive, built with the system C compiler
and ar, with no build-time dependency on the NOLL sources beyond the
public header. Every math builtin becomes a noll_-prefixed wrapper
around the corresponding libm function, and instruction selection
references exactly those names, so a generated object that calls
pow actually references noll_pow and a missing runtime is detectable
at link or load time instead of silently binding to whatever pow
the system library happens to export. The wrappers are deliberately
thin: they preserve libm and IEEE behavior for NaN, infinities,
signed zero and overflow, which means native execution and the
interpreters can disagree at the edges, because the interpreters
report non-finite results as errors while generated code has no
error channel yet and simply propagates the IEEE value. The header
carries the ABI version so future runtime changes can be negotiated
explicitly instead of by symbol accident. Linking a NOLL object
needs the runtime archive and libm, in that order. Input and
output are part of the same interface: `noll_print` writes a value
with a newline and returns it, and `noll_input` reads one double
from standard input, returning 0 when no number can be read; the
interpreters instead report exhausted or unparseable input as a
runtime error, which is the same documented divergence class as
the math domain cases.

The compiler driver is a thin orchestration layer over all of the
above rather than a second implementation of any stage: it reads
the source file, parses it, runs semantic analysis, lowers to IR,
validates and optimizes the IR, lowers to MIR, validates that,
allocates registers, rewrites to allocated MIR, selects x86
instructions, lays out stack frames, lowers the ABI, validates the
machine IR, emits machine code, writes the ELF object, and finally
links. Every stage failure stops the pipeline and is reported with
the stage name and, where the parser or semantic analyzer knows it,
the source line and column. The command line is deliberately small:
an input .noll file, an optional -o output path, -c for object-only
output, -O and --no-optimize for the IR optimizer, dump flags for
MIR, machine IR and emitted code, and --help/--version. Compiling
to an executable links through the system C compiler with a tiny
generated shim whose main prints the NOLL program's result; the
shim's source is written next to the output during the link and
removed afterwards. Renaming the NOLL entry point to noll_main_entry
in the object is what lets the shim provide the real main without a
symbol collision. The runtime archive is located next to the
compiler executable first, then in the build directory, and can be
overridden with NOLL_RUNTIME_LIB; a missing archive is a link-stage
error, not a silent omission. The build system compiles the
runtime from a clean checkout and copies the compiler binary to
NOLL, so no intermediate files ever need to be prepared by hand.
Optimization is on by default and can be disabled for comparison.

The end-to-end differential suite runs the same source programs
through the AST evaluator, the IR interpreter, the optimized IR
interpreter, the MIR interpreter, and a native executable produced
by the driver, comparing results with a relative tolerance for
floating point. The corpus is fixed and covers arithmetic and
precedence, scoping and shadowing, functions and recursion,
branches, loops, short-circuiting, comparisons, builtins, captures
that the language can actually express, large generated
expressions, many-argument calls that spill arguments onto the
stack, and large constant pools. A seeded generator adds bounded
random programs on top: fixed default seed, bounded expression
depth, bounded loop trips, denominators that cannot be zero, and
failure output that prints the seed, the source, the failing stage
and every interpreter's result while saving the program to disk for
reproduction. The one semantic difference the suite pins down
explicitly instead of hiding is error behavior: the interpreters
report division by zero and math domain errors as statuses, while
native code has no error channel yet and propagates IEEE values, so
1/0 prints inf natively and the domain cases produce NaN through
libm. Tests assert that divergence is exactly the documented one
rather than treating the two behaviors as equivalent. Captures in
native code used to be accessed through the callee's own frame slot,
which only agreed with the interpreters when stack layouts happened
to coincide; they are now resolved through a static link. Every
function stores the frame pointer it received in its static link
slot below the saved registers, callers pass the defining
activation's frame pointer in r10 when calling a nested function,
and a capture access walks the lexical chain from the current frame
to the owning activation before touching the variable. The walk is
generated from the functions' lexical parent ids and the frame
layout, is wrapped in an rax save and restore so it cannot clobber a
live allocated value, and gains no heap object and no lifetime
extension: a capture whose defining frame has returned is simply
unreachable in this language, since functions cannot be stored,
passed, or returned as values.
