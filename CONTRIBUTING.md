# Contributing to NOLL

Thanks for your interest in NOLL! It is a small math-oriented
programming language written in C11, focused on symbolic and
numerical mathematics, with a complete native x86-64 backend.
Contributions, ideas and discussions are welcome.

## Getting started

Clone the repository and build with the bundled builder:

```sh
git clone https://github.com/sym-l/noll.git
cd noll
cc -o nob nob.c
./nob -t
```

`./nob` builds the compiler (`build/noll`), the runtime archive (`build/libnollruntime.a`), and
with `-t` builds and runs every test. The alternative test entry
point is:

```sh
make -C tests test
make -C tests clean
```

On Linux x86-64 the test suite also compiles generated programs to
native executables and runs them. It uses the system compiler,
`ar`, and `readelf` for those checks.

## Contributions

Keep changes focused and consistent with the surrounding C code:
small modules, explicit structs, structured status codes instead
of printed errors from library code, and no new dependencies
without a compelling reason. New language or backend features
should come with tests at the layer they touch, and anything that
changes observable semantics should be covered by the differential
tests so the AST evaluator, IR interpreter, MIR interpreter and
native code stay in agreement. Open an issue before starting
larger changes.

## License

Contributions to NOLL are distributed under the BSD 2-Clause
License, the same license as the project itself (see `LICENSE`).
