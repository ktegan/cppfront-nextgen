# cppfront-nextgen

cppfront-nextgen is an independent Cpp2-to-C++ translator based on Herb Sutter's
[cppfront](https://github.com/hsutter/cppfront). Its cleanly layered design
(lexer → parser → IR → lowering) is built for clarity and experimentation.

## Goals

- **A reference implementation that is easy to understand, modify, and
  extend.** Each pipeline stage has one clear input and output, semantic
  transforms are independent of the CLI and editor adapters, and data flow is
  explicit rather than global.
- **A testbed for experiments.** The main use is trying possible new Cpp2
  features or changes to existing ones. Code should be structured so that an
  experiment touches as few stages as possible and is easy to remove.
- **Full Cpp2 compatibility.** The default behavior follows the Cpp2
  language documentation, and the whole upstream regression corpus is part of
  the test suite. Matching upstream cppfront exactly is not a goal: where the
  documentation leaves a rule open, it is chosen by the
  [design principles](#design-principles) and stated in
  [docs/LANGUAGE.md](docs/LANGUAGE.md). Choices that differ from upstream are
  listed in [docs/UPSTREAM_DIFFERENCES.md](docs/UPSTREAM_DIFFERENCES.md).
  Experimental changes are opt-in, so they never change the default
  language; see [docs/EXPERIMENTS.md](docs/EXPERIMENTS.md).
- **Fairly performant and useful.** The command line accepts upstream's
  flags, so `cppfront-nextgen` can stand in for `cppfront` in a build. It also has a
  language server (`cppfront-nextgen-lsp`) and source maps. Translation should stay
  within a small factor of upstream's speed.

Generated Cpp1 is meant to have upstream's semantics. It does not have to
match upstream byte for byte.

## Design principles

cppfront-nextgen is meant to be a clean reference implementation of Cpp2 that is
easy to understand, modify and extend, fairly performant and useful, and
mostly a testbed for experiments. Where the Cpp2 documentation leaves a rule
open, the rule is chosen by these criteria, in order:

0. an option that is clearly superior;
1. the simplest and most consistent rule, one that applies the same way to
   every input;
2. what Cpp2 and upstream cppfront do;
3. the more ergonomic for the user;
4. the more consistent with Cpp1.

The translator does not type-check: it knows only the declared types of
names declared in Cpp2 in the translation unit. A rule that depends on a type
is left to the Cpp1 compiler, through a `static_assert` in the generated Cpp1
where the translator states the rule, or applied only where the type is
visible ([docs/TYPE_INFORMATION.md](docs/TYPE_INFORMATION.md)). A check that
only reports earlier what the Cpp1 compiler already reports clearly is not
added.

## Building and testing

The tests compare against upstream cppfront, so check it out next to this
repository, at `../cppfront` (the audit used commit `66eb614`). CMake fetches
lexy and Catch2.

```sh
cmake -B build -G Ninja
cmake --build build
(cd build && ctest -j6)             # everything; needs g++
(cd build && ctest -j6 -LE corpus)  # all but the corpus checks
./build/cppfront-nextgen-tests "[cli]"   # one tag: [cli], [lsp], [source-map], ...
```

The build produces `build/cppfront-nextgen`, which takes upstream cppfront's flags
(`cppfront-nextgen -help`; `stdout` as the path of `-output`, `-source-map` or `-MF`
writes to the stream), and `build/cppfront-nextgen-lsp`, a Language Server Protocol
server on standard input and output. `-experiment=list` lists the opt-in
language experiments.

The `corpus` label runs the `tools/` scripts, each of which fails on any
regression:

- `corpus-pure2.sh` and `corpus-mixed.sh`: every upstream regression test
  translates, compiles and prints upstream's output, and every `*-error` test
  is rejected.
- `diagnostics-parity.sh`: every `*-error` test is rejected with an error on
  each line upstream reports one.
- `runtime-patches.sh`: the patches in `runtime/` reproduce its headers from
  upstream's (`runtime/README.md`).
- `fuzz-truncation.py` and `fuzz-mutation.py`: no crashes or hangs on
  truncated or randomly edited inputs.
- `self-host.sh`: upstream cppfront, built from our translation of its own
  `reflect.h2`, `cpp2regex.h2` and `cpp2taylor.h2`, builds without new
  warnings and translates every regression test exactly as upstream's own
  build does; `--full` also runs the regex and autodiff tests against the
  translated headers.
- `strict-compile.sh`: the Cpp1 generated for every regression test and port
  compiles under `-Wall -Wextra -Wpedantic` with no warning that upstream's
  Cpp1 lacks, and prints the expected output under AddressSanitizer, UBSan
  and `_GLIBCXX_ASSERTIONS`. The `strict-compile` test checks a subset with
  `-Werror`; `--matrix` runs every program with g++ and with each installed
  Clang major version (and libc++ when it is installed), failing when there is
  no Clang, and the unit tests' programs.
- `poison-last-use.sh`: every program prints its expected output under
  AddressSanitizer and UBSan with each last-use move poisoned, the source
  reset with its storage released, so a view still into a moved local is
  caught (known false positives in `poison-last-use.skip`). The
  `poison-last-use` test runs the last-use and holder ports.
- `self-host-poison.sh`: builds the self-hosted cppfront under
  AddressSanitizer, UBSan and `_GLIBCXX_DEBUG` as translated, with its
  last-use moves poisoned, and as translated with
  `-experiment=owning-last-use`; each must translate the regression tests
  and the ports that apply a metafunction, and run the regex and autodiff
  tests, as a build of upstream's own headers does. It takes about an hour,
  so no ctest test runs it.
- `diff-fuzz.py`: random Cpp2 programs translated by cppfront-nextgen and upstream
  compile, run and print the same output (`--seeds A:B` for a longer run).
- `wild-corpus.py`: Cpp2 written outside the project (the repositories at the
  pinned commits in `wild-corpus.json`, and the code blocks of upstream's
  documentation) is accepted, and its Cpp1 compiles, wherever upstream's is,
  unless its `KNOWN` list explains why not. It downloads the code, so only
  the `wild-corpus-manifest` test, which checks the manifest, runs in ctest.

The `ports` label runs the programs in `tests/ports/` (its `README.md`), and
the `scaling` label runs `scaling.py`, which translates large generated
inputs that once took quadratic time or worse within a time limit.

Without a build type, CMake builds with `-O2 -g` and keeps assertions;
`-DCMAKE_BUILD_TYPE=Debug` builds unoptimized for a debugger. To check with
Clang, configure with `-DCMAKE_CXX_COMPILER=clang++`. For a sanitizer build,
configure with `-DCPPFRONT_NEXTGEN_SANITIZE=ON`. `-DCPPFRONT_NEXTGEN_CLANG_PORTS=ON`
(off by default) also runs every port compiled by clang++, as the
`port-clang-*` tests (label `ports-clang`; `-L '^ports$'` selects only the
compiler's), about 1.5 times the cost of the ports; the ports that the
clang++ `cfail` and `wrong` entries of `strict-compile.sh`'s `KNOWN` list
name, with the reason, are disabled.

Generated code includes the headers in `runtime/`: upstream's runtime with the
patches listed in `runtime/README.md`, under upstream's license
(`runtime/LICENSE`).

## Documentation

- [docs/LANGUAGE.md](docs/LANGUAGE.md): the language rules where the Cpp2
  documentation is silent or open to more than one reading.
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): the pipeline, modules, Cpp2
  coverage, and verification layers.
- [docs/UPSTREAM_DIFFERENCES.md](docs/UPSTREAM_DIFFERENCES.md): every known
  way cppfront-nextgen differs from upstream cppfront.
- [docs/UPSTREAM_AUDIT.md](docs/UPSTREAM_AUDIT.md): comparison with upstream
  behavior, issues, and deliberate differences.
- [docs/TYPE_INFORMATION.md](docs/TYPE_INFORMATION.md): the rules shaped by
  the absence of Cpp1 type information.
- [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md): every diagnostic code, what it
  reports and the section that states its rule.
- [docs/OPEN_QUESTIONS.md](docs/OPEN_QUESTIONS.md): language questions still
  open.
- [docs/EXPERIMENTS.md](docs/EXPERIMENTS.md): opt-in language experiments, and
  how to add and remove one; [docs/experiments/](docs/experiments/) has a page
  per experiment with its motivation, prior art and an example.

## License

cppfront-nextgen is released under the MIT License (`LICENSE`). The runtime headers
in `runtime/` are derived from upstream cppfront and keep its Apache 2.0 with
LLVM Exceptions license (`runtime/LICENSE`).
