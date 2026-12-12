<!--
  Copyright (c) 2026, Voctl
  SPDX-License-Identifier: BSD-2-Clause
-->
# NOLL modules and separate compilation

This document defines the module system as designed for the
target language. The current compiler implements a first
increment of it — file imports with statement splicing and
cycle detection, described at the end of this document — while
namespaces, `pub` visibility, and selective imports remain
sequenced design. Everything between this introduction and the
implementation notes below is the target design, not current
behavior.

## Modules and files

A module is a named collection of declarations in one source file.
The file begins with a module declaration naming it, for example
`module std.io;` for a library module or `module app.main;` for a
program's entry file. Dotted names are namespaces, not directory
paths, although the conventional mapping from module name to file
path (`std.io` -> `std/io.noll`) is what the build will use to find
sources. A program is built from a root module and everything it
transitively imports.

Every top-level declaration is either exported or private. A
declaration is exported when it is marked `pub`; anything without
the marker is visible only inside its own module. Functions, types,
and constants can all be exported. There are no default exports and
no wildcard re-exports in the first version: an importer names
exactly what it uses, which keeps interface surfaces greppable and
makes cyclic dependencies a loud error rather than a silent order
dependence.

## Imports

An import brings selected names from another module into scope:
`import std.io.{puts, eputs};` imports two functions. Importing a
whole module is written `import std.io;` and its names are then
reached qualified, as `std.io.puts(...)`. Both forms are checked
statically: importing a name the target module does not export is
an error at the import site, and using an imported name that was
not imported is an ordinary undefined-name error. There is no
transitive import-through: if module A imports from B, a client of
A does not thereby see B's names, even in A's signatures — a type
used in an exported signature must itself be exported by its own
module and imported by every client that names it.

Name collisions between an import and a local declaration are an
error in the local module's checker, reported at the declaration.
Shadowing an imported name with a local variable inside a function
body is fine, exactly as shadowing behaves everywhere else in the
language.

## Separate compilation and objects

Each source file compiles independently to a relocatable ELF64
object: `noll -c module.noll -o module.o`. The object contains the
module's exported symbols with their ordinary link names, its
undefined references to imported symbols, and nothing else that a
linker needs to resolve. Compiling a module requires the
interfaces of the modules it imports, which are obtained by
compiling those modules first; the build is therefore a simple
topological walk over the import graph, and a cycle in that graph
is an error naming the cycle. There is no whole-program
optimization pass and no link-time code generation: what
`-c` emits is what the linker sees, which keeps incremental builds
honest and object files inspectable with the same tools used for C
objects.

The existing ELF64 writer already produces ET_REL objects with
sections, symbol tables, string tables, a notes section marking
the stack non-executable, internal and external relocations, and a
constant pool — the module increment reuses it unchanged and adds
multiple translation units' worth of symbols, which the writer's
symbol handling already anticipates (locals, globals, undefined
externals, and the entry rename used for linking).

Linking an executable is `noll main.noll -o app`, which compiles
the import graph, invokes the system linker with the object
files, the NOLL runtime archive, and libc, and produces a program
whose entry point is the root module's `main` function. The
generated C shim that calls `noll_main_entry` and prints a legacy
numeric result goes away with the legacy program form; the target
entry contract is a `main` function with the signature the process
startup code expects (below).

## Entry point and program arguments

A program module declares `fn main(args: *const *const char, argc: i32) -> i32`
in the target design — deliberately not the C `main` signature, but
a fixed NOLL signature the runtime shim adapts to: the shim is a
small C file the driver generates, declaring NOLL's `main` as an
ordinary C function with that parameter pattern in registers, so
the adaptation is three instructions of register shuffling in the
shim, not a calling-convention conversion layer in the backend.
The return value becomes the process exit status. Programs that
want the exact C signature declare a `pub` function and link
against a C `main` of their own; the test suite includes such a
program as the interoperability proof (see `docs/c-interop.md`).

## Dependency tracking

The driver records, per object, the interface files it was built
against, and a rebuild is triggered when an imported module's
interface changes. Interfaces are derived from source by the
compiler itself — the exported declarations with their types — and
are never written by hand. There is no package manager, no version
resolution, and no remote fetching in the first version: modules
come from the source tree, the standard library ships with the
compiler, and `NOLL_PATH`-style search directories are a later
convenience that does not change the semantics above. A program
that needs a C library links it by name at the final link step,
in the same invocation that links the NOLL objects.


## Implementation status

Today `import "path";` loads a file at parse time and splices
its top-level statements into the importing program, in order.
Paths resolve relative to the importing file first, then the
working directory, then its parent. Cyclic imports are parse
errors. There is no namespace or visibility: every top-level
name shares one scope, so library authors prefix their names.
The shipped standard library (`std/memory.noll`, `std/string.noll`,
`std/vec.noll`) uses exactly this mechanism. The namespace and
`pub` design above is the direction for a later increment.
