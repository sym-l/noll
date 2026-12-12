<!--
  Copyright (c) 2026, Voctl
  SPDX-License-Identifier: BSD-2-Clause
-->
# NOLL memory model

NOLL programs manage memory explicitly. The compiler allocates
nothing on the user's behalf, there is no garbage collector, and
there is no hidden heap traffic: every byte of storage a program
uses is either part of a stack frame the program's own calls
created, part of a static object, or obtained by the program
through the allocation interface described here. This document
defines where storage lives, how pointers behave, and which
accesses are outside the defined semantics. Stack slots for
scalars, fixed-size arrays, pointers, address-of, dereference,
and the frame layout they need are implemented today and defined
here precisely; heap allocation, static objects, structs, and
pointer arithmetic beyond array indexing are sequenced in the
roadmap and are not current behavior.

## Storage classes

A local variable lives in its function's stack frame for the
duration of the activation. Parameters arrive in registers or on
the stack per the System V classification and are stored to frame
slots by the entry moves; from the program's point of view a
parameter is an ordinary local. A nested function's captured
variable lives in the defining activation's frame and is reached
through the static-link chain for exactly as long as that
activation is alive; because functions are not values, a capture
can never outlive the frame it points into, and the compiler
rejects nothing here — the situation is simply unreachable in a
valid program.

Heap storage is obtained from the `alloc`/`free` builtins,
which wrap the C allocator exposed by the runtime library
(`noll_alloc`/`noll_free`). Allocation returns null on failure
or for a non-positive size. Freeing a null pointer is a no-op. Freeing a pointer
twice, freeing a pointer that did not come from the allocator, or
using a pointer after freeing it are outside the defined
semantics; the language provides the rope and defines the
consequences carelessly-free (the native code does what the
underlying allocator does), because a defined-but-expensive check
on every free would cost more than the programs this language is
for can afford. Ownership stays a convention between programmer
and library, documented at each allocation point.

Static storage (module-level mutable state) does not exist in
the current language: there are no global variables. The only
static storage is immutable string-literal bytes in `.rodata`
and function code; all mutable state lives in activations and
on the heap.

## Pointers and arithmetic

Pointers are typed by their pointee. `*T` is a mutable pointer to
`T`; `*const T` is a pointer whose pointee may not be written
through it. There is one mutability model: `let` bindings are
mutable, `*T` may write, `*const T` may not, a `*T` value may be
assigned where a `*const T` is expected (writability can only be
discarded, never invented), and the checker enforces exactly
that. Address-of (`&x`, `&a[i]`, `&*p` which is just `p`) and
dereference (`*p`) are the primitive operations; the address of a
temporary that is not a variable, an array element, or a
dereference is a compile-time error. A pointer occupies one
machine word (8 bytes, 8-byte aligned) holding a raw address; a
pointer variable's storage is that word. The literal `null` has
the null type, is compatible with every pointer type, and is
represented by the all-zero word; comparing pointers with `==`
and `!=` (including against `null`) is defined, ordering them is
not. There is no pointer arithmetic syntax in this increment:
`p + 1` is a type error. The one sanctioned form of address
computation is indexing — `a[i]` on an array and `p[i]` on a
pointer both compute `base + i * sizeof(pointee)` internally,
which is defined only when the result stays within the array
object the base points into; anything else is outside the defined
semantics. Dereferencing null or a dangling pointer is outside
the defined semantics: native code faults or reads whatever the
address holds, and the interpreters report a runtime error for
addresses outside their memory (for a stale stack address they
read the bytes that were there last, which is itself outside the
language definition — a program must not rely on it).

Pointer-to-integer and integer-to-pointer conversions go through
explicit conversion builtins with the same "no silent conversion"
rule as the numeric types. The checker refuses to confuse a
pointer with an integer anywhere else.

## Arrays

A fixed-size array type `[T; N]` is a contiguous block of `N`
elements of `T` in one stack slot (or, when captured by value
through a pointer, in the caller's frame), with stride
`sizeof(T)` between elements and the alignment of `T`. Indexing
`a[i]` is defined for `0 <= i < N`; the language does not
bounds-check, deliberately: a check on every access is exactly
the kind of hidden cost this language refuses to impose, and the
standard library provides checked accessors for the cases that
want them. Out-of-bounds indexing is outside the defined
semantics — native code reads or writes whatever memory the
computed address names, and the interpreters report a runtime
error only when the address falls outside their memory entirely.
Array initialization `[e0, e1, ...]` is allowed only as a `let`
initializer or a whole-array assignment, its length must match
the declared length exactly, and each element must be compatible
with `T`. Whole-array assignment from another array of the same
type copies element-wise. An array does not decay to a pointer:
to pass an array's storage to a function you write `&a[0]` (or
`&a`), whose type is `*T`, and the callee indexes it as `p[i]`.
Passing an array by value (as a parameter or return type) is not
supported in this increment and is rejected by the checker.
Element types are the scalar types lowered today (`i64`, `f64`,
`bool`); every element occupies one machine word in this
increment, including `bool` (see the type-system document), so
stride and alignment are 8 for every supported element type.

## Structs, enums, and unions

A struct's fields are laid out in declaration order. Each field
starts at the next offset that satisfies its alignment; the
struct's alignment is the maximum of its fields' alignments, and
its size is rounded up to a multiple of its alignment. This is the
C layout rule, chosen so that a struct declared in NOLL and the
same struct declared in a C header have identical offsets, which
is what makes C interoperability of aggregates possible at all.
Field access is `value.field` for values and `ptr.field` (which
means `(*ptr).field`) for pointers; there is no arrow operator.

An enum is a tagged integer: variants carry explicit or sequential
discriminants starting at zero, the representation is the smallest
signed integer type that holds all discriminants (at least
`i32`), and variant access is by name through the type. An enum
value is the discriminant together with the tag; there are no
payloads in the first version, so enums behave exactly like their
C counterparts. A union overlays its members at offset zero with
the size and alignment of its largest member; reading a member
other than the one last written is outside the defined semantics.

Aggregate arguments and results follow the System V AMD64
classification, implemented centrally in `noll_types_classify`:
each field contributes its class at its real offset (integer and
pointer fields INTEGER, `f64` fields SSE), eightbytes merge per
the ABI (INTEGER dominates SSE; any MEMORY eightbyte or a size
over sixteen bytes makes the argument MEMORY), and the
post-merger cleanup rules demote invalid SSEUP sequences to
MEMORY. There are no vector types yet, so SSEUP is implemented
for algorithm completeness but never produced. At `extern "C"`
call sites the ABI lowering allocates eightbytes to GP/XMM
argument registers with whole-aggregate rollback to the stack on
exhaustion, and MEMORY-class results come back through a hidden
structure-return pointer. Internal calls use a separate,
simpler convention — aggregate parameters are the address of a
caller copy and results are written through a hidden result
pointer — so internal layout never has to match C, only value
semantics do. Passing a struct containing `bool` fields to C is
not supported yet because bool fields are word-sized here but
one byte in C, which would change every following offset.

A payload enum value is one object slot of the enum's size:
word 0 is the discriminant tag, payloads follow at their packed
offsets from byte 8. Matching loads the tag once and each bound
payload from its offset (aggregate payloads are copied).


String literals live in the read-only `.rodata` section, each
NUL-terminated, with no runtime allocation and no mutability:
the checker gives them type `*const char`, assignment through
them is a type error, and the bytes are shared only when the
compiler deduplicates identical literals. A string literal's
address is materialized by a RIP-relative LEA against the
`.rodata` section symbol, so the pointer is correct after
linking in both executables and `-c` objects. Embedded NUL
bytes are preserved (the literal's length is tracked beside its
bytes through every compiler layer); C functions see the usual
NUL-terminated view and stop at the first embedded NUL. Char
values loaded through a `*char`/`*const char` pointer are
single bytes sign-extended to the working word; stores through
such a pointer write exactly one byte. Ordinary `char`
variables and `[char; N]` array elements keep the uniform
word-sized slot representation used by every narrow integer
type in noll-owned storage. (One-byte integer types — `i8`, `u8`,
`char` — are byte-exact through pointers and struct fields;
`bool` keeps its own word representation.)

Indexing a pointer stored in a struct field works as in C:
`box.data[i]` adds the offset to the loaded pointer value,
while indexing an array field adds it to the field address.

Heap storage is explicit: `alloc(size)` returns a `*u8` raw
pointer to `size` uninitialized bytes (null for zero or failed
requests), and `free(p)` releases it. `*u8` is the raw-memory
pointer type and converts freely with every other pointer type
(the `void*` round-trip); writing through a narrower pointer
view with indexing uses byte offsets and byte stores. Freed
memory must not be accessed (use-after-free is undefined
behavior). The interpreters bump-allocate from their flat
memories and never reuse freed space within a run, so
use-after-free reads stale bytes there instead of faulting.

## Alignment and initialization

Every object is aligned to its type's alignment. Stack slots are
assigned by the frame layout code so that a slot's offset from the
frame pointer satisfies its alignment, and the frame preserves
the System V invariant that `rsp` is 16-byte aligned immediately
before every `call`. The entry moves that store a parameter into
its slot are part of that contract, not an implementation detail a
program can observe beyond the values themselves.

Local variables are uninitialized until assigned. Reading a
variable before any assignment along a path is outside the defined
semantics for scalars as well: the current pipeline's definite
assignment analysis already rejects the statically obvious cases
for the legacy language, and the typed pipeline inherits that
analysis. Aggregate values are not zero-initialized by the
language; a library function that promises zeroed memory says so
in its contract and implements it with an explicit store loop or
a runtime memset wrapper.
