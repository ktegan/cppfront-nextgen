cmake_minimum_required(VERSION 3.25)

project(cppfront-nextgen
  VERSION 0.1.0
  DESCRIPTION "Cpp2 to Cpp1 compiler (rewrite)"
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

FetchContent_Declare(
  lexy
  GIT_REPOSITORY https://github.com/foonathan/lexy.git
  GIT_TAG        v2025.05.0
)

FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG        v3.7.1
)

# Before the dependencies, so that they are built with the same flags.
# Without a build type, the build is optimized and keeps assertions and debug
# information.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  add_compile_options(-O2 -g)
endif()
option(CPPFRONT_NEXTGEN_SANITIZE "Build with ASan, UBSan, and libstdc++ assertions" OFF)
if(CPPFRONT_NEXTGEN_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_compile_definitions(_GLIBCXX_ASSERTIONS)
  add_link_options(-fsanitize=address,undefined)
endif()

FetchContent_MakeAvailable(lexy Catch2)

find_path(CPPFRONT_NEXTGEN_LIBCLANG_INCLUDE clang-c/Index.h
  HINTS /usr/lib/llvm-21/include /usr/lib/llvm-20/include /usr/lib/llvm-19/include)
find_library(CPPFRONT_NEXTGEN_LIBCLANG_LIBRARY clang
  HINTS /usr/lib/llvm-21/lib /usr/lib/llvm-20/lib /usr/lib/llvm-19/lib)

set(CPPFRONT_NEXTGEN_UPSTREAM_BIN "" CACHE FILEPATH
  "Optional upstream cppfront executable for live oracle comparisons")
if(NOT CPPFRONT_NEXTGEN_UPSTREAM_BIN)
  find_program(CPPFRONT_NEXTGEN_UPSTREAM_BIN cppfront
    HINTS "${CMAKE_CURRENT_SOURCE_DIR}/../cppfront" NO_DEFAULT_PATH)
endif()

add_library(cppfront-nextgen
  src/source.cpp
  src/cpp1_model.cpp
  src/lexy_lexer.cpp
  src/cpp2_validation.cpp
  src/try_operator.cpp
  src/function_expressions.cpp
  src/parser.cpp
  src/parser_context.cpp
  src/statement_parser.cpp
  src/ir_builder.cpp
  src/symbol_resolver.cpp
  src/declaration_bindings.cpp
  src/member_calls.cpp
  src/declaration_order.cpp
  src/operator_calls.cpp
  src/scope_model.cpp
  src/include_policy.cpp
  src/included_headers.cpp
  src/reflection.cpp
  src/regex_metafunction.cpp
  src/trait_metafunction.cpp
  src/pretty_print.cpp
  src/autodiff_metafunction.cpp
  src/generated_members.cpp
  src/known_types.cpp
  src/safety.cpp
  src/check/comparisons.cpp
  src/check/dangling.cpp
  src/check/holder_sites.cpp
  src/check/language_rules.cpp
  src/check/pointer_checks.cpp
  src/flow/cfg.cpp
  src/flow/definite_init.cpp
  src/flow/last_use.cpp
  src/capture_changes.cpp
  src/lowering.cpp
  src/emitter.cpp
  src/layout.cpp
  src/piece_graph.cpp
  src/lowering_detail.cpp
  src/cpp1_expression_renderer.cpp
  src/cpp1_type_renderer.cpp
  src/type_model.cpp
  src/constraint_checker.cpp
  src/exclusivity.cpp
  src/inspect_patterns.cpp
  src/expression_parser.cpp
  src/translator.cpp
  src/language_server.cpp
  src/json.cpp
  src/lsp.cpp
)

target_include_directories(cppfront-nextgen PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(cppfront-nextgen PRIVATE
  foonathan::lexy
)
target_compile_definitions(cppfront-nextgen PUBLIC CPPFRONT_NEXTGEN_VERSION="${PROJECT_VERSION}")

add_executable(cppfront-nextgen-bin src/main.cpp)
target_link_libraries(cppfront-nextgen-bin PRIVATE cppfront-nextgen)
set_target_properties(cppfront-nextgen-bin PROPERTIES OUTPUT_NAME cppfront-nextgen)

add_executable(cppfront-nextgen-lsp src/lsp_main.cpp)
target_link_libraries(cppfront-nextgen-lsp PRIVATE cppfront-nextgen)

# Compares the declaration bindings with lowering's text scans (tests/tools/binding_shadow.cpp).
add_executable(cppfront-nextgen-binding-shadow tests/tools/binding_shadow.cpp)
target_link_libraries(cppfront-nextgen-binding-shadow PRIVATE cppfront-nextgen)

enable_testing()

# Precompiled headers for the Cpp1 that the tests compile with g++ (tools/pch.sh):
# pch/<variant>/<header>/ for each set of flags the tests use and each header that
# such Cpp1 often includes first. Clang builds have none.
set(CPPFRONT_NEXTGEN_PCH_DIR "")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(CPPFRONT_NEXTGEN_PCH_DIR ${CMAKE_CURRENT_BINARY_DIR}/pch)
  set(CPPFRONT_NEXTGEN_PCH_FILES)
  # <variant>|<flags>|<headers>: the ports and unit tests, corpus-mixed.sh, and
  # corpus-pure2.sh. -Werror=narrowing is the ports'; a narrowing in a header fails
  # the build.
  foreach(variant "c++23|-std=c++23|cpp2util.h;iostream"
      "c++23-pthread|-std=c++23 -pthread|cpp2util.h"
      "c++23-pthread-include-std|-std=c++23 -DCPP2_INCLUDE_STD=Yes -pthread|cpp2util.h")
    string(REPLACE "|" ";" variant "${variant}")
    list(GET variant 0 name)
    list(GET variant 1 flags)
    list(SUBLIST variant 2 -1 headers)
    separate_arguments(flags UNIX_COMMAND "${flags}")
    foreach(header ${headers})
      if(header MATCHES "\\.h$")
        set(spelled "\"${header}\"")
      else()
        set(spelled "<${header}>")
      endif()
      set(dir ${CPPFRONT_NEXTGEN_PCH_DIR}/${name}/${header})
      # The header is precompiled as a file that includes it, as the Cpp1 does.
      set(stub ${CPPFRONT_NEXTGEN_PCH_DIR}/stub/${header}.h)
      file(CONFIGURE OUTPUT ${stub} CONTENT "#include ${spelled}\n")
      file(CONFIGURE OUTPUT ${dir}/${header} CONTENT "#include_next ${spelled}\n")
      add_custom_command(OUTPUT ${dir}/${header}.gch
        COMMAND ${CMAKE_CXX_COMPILER} ${flags} -Werror=narrowing
          -I ${CMAKE_CURRENT_SOURCE_DIR}/runtime -x c++-header
          ${stub} -o ${dir}/${header}.gch -MD -MF ${dir}/${header}.d
        DEPENDS ${stub}
        DEPFILE ${dir}/${header}.d
        COMMENT "Precompiling ${header} (${name})"
        VERBATIM)
      list(APPEND CPPFRONT_NEXTGEN_PCH_FILES ${dir}/${header}.gch)
    endforeach()
  endforeach()
  add_custom_target(cppfront-nextgen-pch ALL DEPENDS ${CPPFRONT_NEXTGEN_PCH_FILES})
endif()

add_executable(cppfront-nextgen-tests
  tests/unit/autodiff_test.cpp
  tests/unit/cli_test.cpp
  tests/unit/cpp1_model_test.cpp
  tests/unit/cpp2_validation_test.cpp
  tests/unit/declaration_bindings_test.cpp
  tests/unit/declaration_order_test.cpp
  tests/unit/emitter_test.cpp
  tests/unit/experiment_checked_arithmetic_test.cpp
  tests/unit/experiment_defer_test.cpp
  tests/unit/experiment_exclusivity_test.cpp
  tests/unit/experiment_unsafe_test.cpp
  tests/unit/experiment_destructuring_test.cpp
  tests/unit/experiment_given_test.cpp
  tests/unit/experiment_trait_test.cpp
  tests/unit/experiment_adt_test.cpp
  tests/unit/experiment_patterns_test.cpp
  tests/unit/experiment_condition_bindings_test.cpp
  tests/unit/experiment_let_else_test.cpp
  tests/unit/experiment_next_list_test.cpp
  tests/unit/experiment_try_operator_test.cpp
  tests/unit/experiment_newtype_test.cpp
  tests/unit/experiment_delegate_test.cpp
  tests/unit/experiment_linear_test.cpp
  tests/unit/experiment_use_after_move_test.cpp
  tests/unit/experiment_interface_defaults_test.cpp
  tests/unit/experiment_sealed_test.cpp
  tests/unit/experiment_lazy_test.cpp
  tests/unit/experiment_comprehension_test.cpp
  tests/unit/experiment_type_operators_test.cpp
  tests/unit/experiments_test.cpp
  tests/unit/golden_test.cpp
  tests/unit/included_headers_test.cpp
  tests/unit/main.cpp
  tests/unit/language_server_test.cpp
  tests/unit/lexer_test.cpp
  tests/unit/lsp_test.cpp
  tests/unit/ir_walk_test.cpp
  tests/unit/mutation_test.cpp
  tests/unit/parallel_test.cpp
  tests/unit/pipeline_test.cpp
  tests/unit/cpp1_expression_renderer_test.cpp
  tests/unit/parser_test.cpp
  tests/unit/parser_context_test.cpp
  tests/unit/parser_trace_test.cpp
  tests/unit/parser_hang_test.cpp
  tests/unit/upstream_corpus_test.cpp
  tests/unit/upstream_integration_test.cpp
  tests/unit/reflection_test.cpp
  tests/unit/regex_test.cpp
  tests/unit/runtime_test.cpp
  tests/unit/safety_test.cpp
  tests/unit/scaling_test.cpp
  tests/unit/scope_model_test.cpp
  tests/unit/source_map_test.cpp
  tests/unit/source_model_test.cpp
  tests/unit/type_model_test.cpp
)

add_dependencies(cppfront-nextgen-tests cppfront-nextgen-bin cppfront-nextgen-lsp)
if(CPPFRONT_NEXTGEN_PCH_DIR)
  add_dependencies(cppfront-nextgen-tests cppfront-nextgen-pch)
endif()

target_compile_definitions(cppfront-nextgen-tests PRIVATE
  CPPFRONT_NEXTGEN_UPSTREAM_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../cppfront"
  CPPFRONT_NEXTGEN_RUNTIME_INCLUDE="${CMAKE_CURRENT_SOURCE_DIR}/runtime"
  CPPFRONT_NEXTGEN_GXX="${CMAKE_CXX_COMPILER}"
  CPPFRONT_NEXTGEN_PCH_DIR="${CPPFRONT_NEXTGEN_PCH_DIR}"
  CPPFRONT_NEXTGEN_CLI="$<TARGET_FILE:cppfront-nextgen-bin>"
  CPPFRONT_NEXTGEN_LSP="$<TARGET_FILE:cppfront-nextgen-lsp>"
  CPPFRONT_NEXTGEN_UPSTREAM_TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../cppfront/regression-tests/test-results"
  CPPFRONT_NEXTGEN_UPSTREAM_BIN="${CPPFRONT_NEXTGEN_UPSTREAM_BIN}"
  CPPFRONT_NEXTGEN_PORTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/ports"
)

if(CPPFRONT_NEXTGEN_LIBCLANG_INCLUDE AND CPPFRONT_NEXTGEN_LIBCLANG_LIBRARY)
  target_sources(cppfront-nextgen-tests PRIVATE
    tests/support/clang_semantic_oracle.cpp
    tests/unit/upstream_semantic_test.cpp
  )
  target_include_directories(cppfront-nextgen-tests PRIVATE
    ${CPPFRONT_NEXTGEN_LIBCLANG_INCLUDE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/support
  )
  target_link_libraries(cppfront-nextgen-tests PRIVATE ${CPPFRONT_NEXTGEN_LIBCLANG_LIBRARY})
  target_compile_definitions(cppfront-nextgen-tests PRIVATE CPPFRONT_NEXTGEN_HAS_LIBCLANG=1)
endif()

target_link_libraries(cppfront-nextgen-tests PRIVATE
  cppfront-nextgen
  Catch2::Catch2WithMain
)

# Warnings for the project's own code only. Aggregates are initialized
# partially by design, leaving the other members to their defaults. A function
# name used as a condition, such as `!f`, is an error.
foreach(target cppfront-nextgen cppfront-nextgen-bin cppfront-nextgen-lsp cppfront-nextgen-binding-shadow
    cppfront-nextgen-tests)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wswitch -Wno-missing-field-initializers
    -Werror=address)
endforeach()

include(CTest)
include(Catch)
# Each test case runs as its own process under `ctest -j`; scratch files stay in
# the build tree.
set(CPPFRONT_NEXTGEN_TEST_TMPDIR ${CMAKE_CURRENT_BINARY_DIR}/test-tmp)
file(MAKE_DIRECTORY ${CPPFRONT_NEXTGEN_TEST_TMPDIR})
catch_discover_tests(cppfront-nextgen-tests TEST_SPEC "~[scaling]"
  PROPERTIES ENVIRONMENT "TMPDIR=${CPPFRONT_NEXTGEN_TEST_TMPDIR}")
# The `[scaling]` cases compare translation times, so they run as one test
# alone, never beside compiles, in six shards at once. The output of a shard
# that fails is printed, with each case's time.
add_test(NAME scaling-cases COMMAND bash -c [[
  out=$(mktemp -d)
  for shard in 0 1 2 3 4 5; do
    { "$0" "[scaling]" --shard-count 6 --shard-index $shard --durations yes \
        > "$out/$shard" 2>&1; echo $? > "$out/$shard.status"; } &
  done
  wait
  status=0
  for shard in 0 1 2 3 4 5; do
    if [ "$(cat "$out/$shard.status")" != 0 ]; then
      echo "scaling shard $shard failed:"; cat "$out/$shard"; status=1
    fi
  done
  rm -r "$out"
  exit $status]] $<TARGET_FILE:cppfront-nextgen-tests>)
set_tests_properties(scaling-cases PROPERTIES RUN_SERIAL TRUE
  ENVIRONMENT "TMPDIR=${CPPFRONT_NEXTGEN_TEST_TMPDIR}")


# Whole-corpus checks with the tools/ scripts (label `corpus`); see "Verification
# Layers" in docs/ARCHITECTURE.md. pure2-last-use iterates single values as
# `for (x) do`, where `(x)` is grouping (docs/UPSTREAM_AUDIT.md, "`for (x) do`"),
# and uses assignments as values ("Assignments as values"), and
# pure2-types-order-independence-and-nesting names a parameter in a member
# function's function expression without capturing it ("Out-of-line member
# functions"), so they are rewritten first (tools/upstream-rewrites.pl).
# With Clang, upstream's Clang results are the reference, and pure2-last-use
# also fails to compile there as it does upstream.
set(CPPFRONT_NEXTGEN_CORPUS_ENVIRONMENT
  "BIN=$<TARGET_FILE:cppfront-nextgen-bin>"
  "UPSTREAM=${CMAKE_CURRENT_SOURCE_DIR}/../cppfront"
  "CXX=${CMAKE_CXX_COMPILER}"
  "JOBS=4"
  "PCH=${CPPFRONT_NEXTGEN_PCH_DIR}"
  "REWRITTEN=pure2-last-use pure2-types-order-independence-and-nesting")
# pure2-forward-return-diagnostics-error's `return i;` of a local `int` is a
# by-value `-> forward _` return here (docs/UPSTREAM_DIFFERENCES.md).
set(CPPFRONT_NEXTGEN_CORPUS_ALLOW "pure2-forward-return-diagnostics-error")
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  list(APPEND CPPFRONT_NEXTGEN_CORPUS_ENVIRONMENT "RESULTS=clang-19-c++23-libcpp")
  string(APPEND CPPFRONT_NEXTGEN_CORPUS_ALLOW
    " pure2-last-use pure2-hashable pure2-interpolation mixed-is-as-variant")
endif()
list(APPEND CPPFRONT_NEXTGEN_CORPUS_ENVIRONMENT "ALLOW=${CPPFRONT_NEXTGEN_CORPUS_ALLOW}")
foreach(check corpus-pure2 corpus-mixed diagnostics-parity)
  add_test(NAME ${check} COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/${check}.sh)
  set_tests_properties(${check} PROPERTIES LABELS corpus PROCESSORS 4
    ENVIRONMENT "${CPPFRONT_NEXTGEN_CORPUS_ENVIRONMENT};OUT=${CMAKE_CURRENT_BINARY_DIR}/corpus/${check}")
endforeach()
# diagnostics-parity.sh translates one file at a time.
set_tests_properties(diagnostics-parity PROPERTIES PROCESSORS 1)
# Upstream cppfront built from our translation of its .h2 sources translates the
# corpus exactly as upstream's own build does.
add_test(NAME self-host COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/self-host.sh)
set_tests_properties(self-host PROPERTIES LABELS corpus PROCESSORS 4
  ENVIRONMENT "${CPPFRONT_NEXTGEN_CORPUS_ENVIRONMENT};OUT=${CMAKE_CURRENT_BINARY_DIR}/corpus/self-host")
# The runtime patches reproduce the runtime headers from upstream's (runtime/README.md).
add_test(NAME runtime-patches COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/runtime-patches.sh)
set_tests_properties(runtime-patches PROPERTIES LABELS corpus
  ENVIRONMENT "${CPPFRONT_NEXTGEN_CORPUS_ENVIRONMENT};OUT=${CMAKE_CURRENT_BINARY_DIR}/corpus/runtime-patches")
add_test(NAME fuzz-truncation COMMAND python3
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/fuzz-truncation.py --bin $<TARGET_FILE:cppfront-nextgen-bin>
  --out ${CMAKE_CURRENT_BINARY_DIR}/corpus/fuzz-truncation --jobs 4)
add_test(NAME fuzz-mutation COMMAND python3
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/fuzz-mutation.py --bin $<TARGET_FILE:cppfront-nextgen-bin>
  --out ${CMAKE_CURRENT_BINARY_DIR}/corpus/fuzz-mutation --per-file 5 --jobs 4)
# Random programs translated by cppfront-nextgen and upstream, compiled, run and compared.
add_test(NAME diff-fuzz COMMAND python3
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/diff-fuzz.py --bin $<TARGET_FILE:cppfront-nextgen-bin>
  --upstream-bin ${CMAKE_CURRENT_BINARY_DIR}/upstream/cppfront
  --out ${CMAKE_CURRENT_BINARY_DIR}/corpus/diff-fuzz --seeds 1:41 --jobs 4 --no-reduce)
set_tests_properties(fuzz-truncation fuzz-mutation diff-fuzz PROPERTIES LABELS corpus PROCESSORS 4)
# Generated last-use cases in which a holder outlives its owner's last mention,
# compiled with sanitizers and run.
add_test(NAME uaf-fuzz COMMAND python3
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/uaf-fuzz.py --bin $<TARGET_FILE:cppfront-nextgen-bin>
  --out ${CMAKE_CURRENT_BINARY_DIR}/corpus/uaf-fuzz --seeds 1:9 --cases 50 --jobs 4 --expect-clean)
set_tests_properties(uaf-fuzz PROPERTIES LABELS corpus PROCESSORS 4 COST 60)
# Mutations of a fixed sample of the last-use ports and programs that keep a moved
# value's referents in use longer, compiled with sanitizers and run.
add_test(NAME uaf-mutate COMMAND python3
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/uaf-mutate.py --bin $<TARGET_FILE:cppfront-nextgen-bin>
  --out ${CMAKE_CURRENT_BINARY_DIR}/corpus/uaf-mutate --seed 1 --programs last-use --max-programs 12
  --max-sites 2 --group 8 --no-overpin --jobs 4 --expect-clean)
set_tests_properties(uaf-mutate PROPERTIES LABELS corpus PROCESSORS 4 COST 60)
# Cases built from a sample of a catalog of standard APIs that refer into an
# argument or object, its owner moved at its last use, compiled with
# sanitizers and run.
add_test(NAME uaf-api COMMAND python3
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/uaf-api.py --bin $<TARGET_FILE:cppfront-nextgen-bin>
  --out ${CMAKE_CURRENT_BINARY_DIR}/corpus/uaf-api --smoke --jobs 4 --expect-clean)
set_tests_properties(uaf-api PROPERTIES LABELS corpus PROCESSORS 4 COST 60)
# docs/DIAGNOSTICS.md is generated from tools/diagnostic-codes.txt, which names every code in src/.
add_test(NAME diagnostic-codes COMMAND python3
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/diagnostic-codes.py --check)
# wild-corpus.py downloads outside Cpp2 code, so only its manifest is tested.
add_test(NAME wild-corpus-manifest COMMAND python3
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/wild-corpus.py --check-manifest)
set_tests_properties(wild-corpus-manifest PROPERTIES LABELS corpus)
# A subset of the corpus compiles with -Werror, sanitizers and library assertions,
# and runs; `tools/strict-compile.sh --matrix` checks every program with each compiler.
add_test(NAME strict-compile COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/strict-compile.sh --fast)
set_tests_properties(strict-compile PROPERTIES LABELS corpus PROCESSORS 4
  ENVIRONMENT "${CPPFRONT_NEXTGEN_CORPUS_ENVIRONMENT};OUT=${CMAKE_CURRENT_BINARY_DIR}/corpus/strict-compile")
# The last-use and holder ports with each last-use move poisoned under the
# sanitizers; `tools/poison-last-use.sh all` runs every program. Like the uaf-*
# tests, it compiles with its own default compiler (clang++ when installed).
add_test(NAME poison-last-use COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/poison-last-use.sh --fast)
set(poison_environment ${CPPFRONT_NEXTGEN_CORPUS_ENVIRONMENT})
list(FILTER poison_environment EXCLUDE REGEX "^CXX=")
set_tests_properties(poison-last-use PROPERTIES LABELS corpus PROCESSORS 4
  ENVIRONMENT "${poison_environment};JOBS=4;OUT=${CMAKE_CURRENT_BINARY_DIR}/corpus/poison-last-use")
# The declaration bindings beside lowering's text scans of names, over the ports
# and the upstream corpus; the log lists where they disagree.
add_test(NAME binding-shadow COMMAND cppfront-nextgen-binding-shadow
  ${CMAKE_CURRENT_SOURCE_DIR}/tests/ports ${CMAKE_CURRENT_SOURCE_DIR}/../cppfront/regression-tests)
set_tests_properties(binding-shadow PROPERTIES LABELS corpus TIMEOUT 900)
# Large generated inputs that once took quadratic time or worse (label `scaling`).
add_test(NAME scaling COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/scaling.py
  --bin $<TARGET_FILE:cppfront-nextgen-bin> --out ${CMAKE_CURRENT_BINARY_DIR}/scaling)
set_tests_properties(scaling PROPERTIES LABELS scaling TIMEOUT 900)
# The longest tests start first until ctest has measured them (COST, about their
# seconds in a -j6 run); a test that needs 4 processors otherwise waits until no
# other test is left to start.
foreach(cost corpus-pure2:160 binding-shadow:110 fuzz-truncation:80 corpus-mixed:80
    self-host:45 diff-fuzz:45 fuzz-mutation:30 scaling:30 poison-last-use:30 strict-compile:15)
  string(REPLACE ":" ";" cost "${cost}")
  list(GET cost 0 test)
  list(GET cost 1 seconds)
  set_tests_properties(${test} PROPERTIES COST ${seconds})
endforeach()

# Programs ported by hand from Cpp1 material (label `ports`); see tests/ports/README.md.
file(GLOB_RECURSE CPPFRONT_NEXTGEN_PORTS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/ports/*.cpp2)
# A `.tu.cpp2` file is a translation unit that a port links (`// link:`).
list(FILTER CPPFRONT_NEXTGEN_PORTS EXCLUDE REGEX "\\.tu\\.cpp2$")
# With CPPFRONT_NEXTGEN_CLANG_PORTS, each port also runs compiled by clang++, without
# precompiled headers (label `ports-clang`). The ports that fail with Clang are
# the clang++ cfail and wrong entries of tools/strict-compile.sh's KNOWN list,
# which give the reason; their port-clang-* tests are disabled.
option(CPPFRONT_NEXTGEN_CLANG_PORTS "Also run the ports compiled by clang++ (label ports-clang)" OFF)
if(CPPFRONT_NEXTGEN_CLANG_PORTS)
  find_program(CPPFRONT_NEXTGEN_CLANG_CXX clang++ REQUIRED)
  set(known ${CMAKE_CURRENT_SOURCE_DIR}/tools/strict-compile.sh)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${known})
  file(STRINGS ${known} clang_failing_ports
    REGEX "^ports/[^ ]+ (cfail|wrong) clang\\+\\+:")
  list(TRANSFORM clang_failing_ports REPLACE "^ports/([^ ]+) .*" "\\1")
  list(TRANSFORM clang_failing_ports REPLACE "/" "-")
endif()
foreach(port ${CPPFRONT_NEXTGEN_PORTS})
  file(RELATIVE_PATH port_name ${CMAKE_CURRENT_SOURCE_DIR}/tests/ports ${port})
  string(REGEX REPLACE "\\.cpp2$" "" port_name ${port_name})
  string(REPLACE "/" "-" port_name ${port_name})
  add_test(NAME port-${port_name} COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/run-port.sh
    $<TARGET_FILE:cppfront-nextgen-bin> ${CMAKE_CXX_COMPILER}
    ${CMAKE_CURRENT_SOURCE_DIR}/runtime ${port}
    ${CMAKE_CURRENT_BINARY_DIR}/ports/${port_name})
  set_tests_properties(port-${port_name} PROPERTIES LABELS ports
    ENVIRONMENT "PCH=${CPPFRONT_NEXTGEN_PCH_DIR}")
  if(CPPFRONT_NEXTGEN_CLANG_PORTS)
    add_test(NAME port-clang-${port_name} COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tools/run-port.sh
      $<TARGET_FILE:cppfront-nextgen-bin> ${CPPFRONT_NEXTGEN_CLANG_CXX}
      ${CMAKE_CURRENT_SOURCE_DIR}/runtime ${port}
      ${CMAKE_CURRENT_BINARY_DIR}/ports-clang/${port_name})
    set(disabled OFF)
    if(port_name IN_LIST clang_failing_ports)
      set(disabled ON)
    endif()
    set_tests_properties(port-clang-${port_name} PROPERTIES LABELS ports-clang
      ENVIRONMENT "PCH=" DISABLED ${disabled})
  endif()
endforeach()
# run-port.sh refuses a header outside the port's directory, which its
# scratch directory would not hold.
add_test(NAME port-header-outside COMMAND bash -c [=[
  dir=$1/port-header-outside && rm -rf "$dir" && mkdir -p "$dir/p" || exit 1
  echo 'u: () -> int = 3;' > "$dir/u.h2"
  printf '#include "../u.h2"\nmain: () = { }\n' > "$dir/p/m.cpp2"
  output=$(bash "$0" "$2" "$3" "$4" "$dir/p/m.cpp2" "$dir/scratch") && exit 1
  [[ $output == *"is outside the program's directory"* && ! -e $dir/u.h ]]]=]
  ${CMAKE_CURRENT_SOURCE_DIR}/tools/run-port.sh ${CMAKE_CURRENT_BINARY_DIR}
  $<TARGET_FILE:cppfront-nextgen-bin> ${CMAKE_CXX_COMPILER} ${CMAKE_CURRENT_SOURCE_DIR}/runtime)
