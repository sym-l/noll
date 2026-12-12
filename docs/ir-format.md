# NOLL IR binary format

The binary format is the on-disk form of the IR described in
`docs/ir-spec.md`. It is version 9, little-endian, and contains no C
structs, pointers, or padding: every integer is stored in a fixed width
(unsigned 32-bit counts and lengths, signed 32-bit ids and operands,
64-bit doubles by bit pattern), and strings are length-prefixed byte
strings without a terminating NUL. Serializing the same module twice
always produces the same bytes, and a serialize–deserialize–serialize
round trip preserves them exactly.

The layout is a twelve-byte header followed by one record per function.
The header is the four magic bytes `NOLL`, a `u32` version (currently
`9`; older versions are rejected), and a `u32` function count. A
module record ends with the string table (count, then each
entry as a `u32` byte length plus raw bytes), added in v9 for
string literals; v6 added per-call aggregate metadata, v7 the
function-pointer instructions, and v8 per-parameter kinds. Each function record then stores, in
this order: signed function id, signed lexical parent id, the function
name as a length-prefixed string, the parameter count followed by each
parameter as a string and a signed parameter variable id, the capture
count followed by each capture as four signed ids (local, source
function, source variable, integer-kind flag), the instruction count, and finally the
instructions themselves. Each instruction is stored as a one-byte
opcode, unsigned 32-bit line and column, six signed 32-bit fields
(destination, source1, source2, label, variable id, function id), the
64-bit double constant, signed unary and binary operator codes, two
kind bytes (destination kind and, for `CAST`, source kind; 0 float,
1 integer, 2 boolean), a signed 64-bit integer constant, an
unsigned 32-bit array length (nonzero only on `DECLARE` of an
array variable), a length-prefixed optional name (`0xFFFFFFFF`
encodes a null name), an argument count, and that many signed
argument temps. Nothing trails the last instruction; trailing
bytes are an error.

The reader never trusts counts from the stream. A count is rejected if
it exceeds its limit (100000 functions, parameters, captures or call
arguments; 1000000 instructions; 1 MiB per string) or if the remaining
input cannot possibly contain that many minimum-size records. Every
read is bounds-checked, allocation sizes are checked for overflow, and
the partially built module is freed on any failure. After decoding,
the module must pass `ir_validate()` in full — opcodes, operands,
labels, call targets, result-slot shape and both definite-assignment
analyses — or deserialization fails with `IR_SER_INVALID_DATA` and no
module is returned. Bad magic is invalid data, a version other than 9
is `IR_SER_UNSUPPORTED_VERSION`, and running out of input mid-record is
invalid data rather than a crash.

Versioning is by the header field only. A future format revision would
increment it, and older readers must reject newer versions rather than
guess. Field order within a record is part of the format: appending
new per-function or per-instruction data requires a new version, not
an extended v1 stream, because the reader determines the end of the
module by position, not by length prefixes at the top level.
