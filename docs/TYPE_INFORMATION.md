# Limits without type information

cppfront-nextgen does not type-check Cpp1. It knows the declared types of names
declared in Cpp2 in this translation unit (`this` and `that` are of the type
whose member function declares them), the passing styles of functions
declared here, and the type IR that metafunctions see. It does not know the
type of an arbitrary expression, the members of a type from a Cpp1 header,
overload sets, argument-dependent lookup, base-class members, or whether a
Cpp1 name is a type, a template, a concept or a value. Of the standard
library it knows the class names of strings, containers, smart pointers,
`std::function` and `std::any`: such a class owns what it holds, `in`
passes it by reference, as it does every class, and `std::string(...)`
constructs one. It also knows that `std::pair(...)` and `std::tuple(...)`
construct a tuple, whose elements are the template arguments or, when they
are deduced, the arguments' types. It knows the standard locks (`std::unique_lock`,
`std::shared_lock`, `std::lock_guard`, `std::scoped_lock`), which
`std::scoped_lock(m)` constructs and whose locals are never moved at their
last use, and the mutexes, condition variables and threads, which have no
copy assignment, so a converting constructor gives a type with such a member
no assignment.

Where a rule depends on a type, the translator does one of three things:

- **Asks the Cpp1 compiler** through a `static_assert`, a constrained helper,
  an `if constexpr (requires ...)` guard or a macro that dispatches on
  `CPP2_TYPEOF`. The rule is exact, and its error comes from the Cpp1 compile.
- **Applies the rule only where the type is visible.** It applies to names
  declared here with a written or simply deduced type, and other operands are
  left to Cpp1 or unchecked.
- **Uses a syntactic rule** that is the same for every type, even where a
  type would allow a better result.

This document lists the features, checks and decisions shaped by that
constraint. It gives each rule and what it costs; [LANGUAGE.md](LANGUAGE.md)
states the rules in full.

## Included `.h2` headers

The declarations of an included `.h2` header are declarations of this
translation unit ([LANGUAGE.md](LANGUAGE.md) "Included `.h2` headers"), so
"declared here" below includes them. The translator reads them without
their function bodies' statements, before the file's metafunctions run, so
an `@impl` or `@given` of a header's `@trait` is checked as one of the
file's own.

## Moves and last use

- **Move or forward.** A definite last use is `cpp2::move(x)` only when the
  declared type of the local or `copy`/`move` parameter is visibly an object
  type. That means a fundamental type, a pointer, or a type this translation
  unit declares (or an alias of one). Any other type may be a Cpp1 reference
  (`std::vector<T>::reference`, `cpp1_ref<T>`, a template parameter, a
  member of a specialization), so its last use is
  `CPP2_FORWARD(x)`. This still moves an rvalue. Cost: library types such as
  `std::string` read as `CPP2_FORWARD(s)` in the output.
- **Callee parameters are known in part.** A last-use argument is moved
  whatever the parameter is, unless the parameter is known to be a
  non-const lvalue reference: one of a function that Cpp1 lines declare,
  also a member function of a Cpp1 class called on an object of that class,
  or of a listed standard function or member, as `std::exchange(x, 0)`,
  `a.compare_exchange_strong(e, d)` or a distribution's `d(gen)` ([LANGUAGE.md](LANGUAGE.md)
  "Reference parameters"). A last use passed to such a parameter of a
  callee the translator does not see (a function of a Cpp1 header, an
  `inout` parameter of a function expression called through a
  `std::function`) does not compile; one moved
  into an `inout` parameter of a function or constructor declared here is
  `inout-last-use`, as is one forwarded there, other than a `forward`
  parameter that is not a statement parameter constructed from a
  parenthesized list, whose type is not visibly a reference, a type parameter, a
  member type of a specialization or a specialization of a template neither
  declared here nor a standard class template; the
  candidates are those viable for the argument count, where a last argument
  `xs...` passes any number, so a type with a copy
  constructor hides an `inout` converting constructor's last use. An
  argument of a Cpp1 type may convert to the constructed type and be
  copied, so its last use passed to such a constructor is moved and Cpp1
  rejects the binding. A later mention (`_ = x;`) is
  the workaround. The `move-only-to-known-callees`
  experiment moves only into callees known to take the argument by value or
  rvalue reference. Those are functions of this program, so it copies into
  library calls instead.
- **Member copies.** The `member-copied-not-moved` warning (`p.m` copied out
  of a `move` parameter) is limited to a whole initializer, an `=` source or
  a returned value, since a callee may not copy, so `p.a + p.b` is not
  reported. A member known to have a fundamental, pointer or lvalue reference
  type, which a move copies too, is not reported; a member of unknown type
  is, though it may be cheap to copy.
- **Holders.** Whether a value refers to the objects it is made from is
  read from known types: a holder type is a standard view (also a range
  view such as `std::generator` or `std::ranges::subrange`), a type of this
  program (also of an included `.h2` header) or a class that a Cpp1 line
  declares at namespace scope or nested in such a class, with a data member or base that is a
  pointer, a reference or of a holder type, or a template with a pointer
  or a holder type among its arguments. A call of a function of this program, or of
  one a Cpp1 line declares at namespace scope, or of a member function of
  such a Cpp1 class on an object of a known type (also a static one, or an
  `operator[]` or `operator*`), whose written return
  type is a pointer, a reference, a holder type or (for a function of this
  program) a `decltype`, which may be one, refers into its
  arguments (a Cpp1 `T&` only when `T` is a holder type or one the
  translator cannot see, since a deduced local copies the `T`), and so does a member or UFCS call `o.f()` of unknown result
  type on an object of a type the translator cannot see (unknown, a template parameter, a
  `decltype` or a type depending on one, or a class neither of `std` nor
  declared here or by a Cpp1 line), whatever the member, and a call of a
  macro the file defines. The type of a data member `o.m` of such a Cpp1
  class, not a template, is the type its declaration writes when that names
  only `std`, fundamental types and types the translator finds, with no
  pointer, reference or array, `std::string` of
  `struct rec { std::string text; };`, so `o.text.substr(3)` is a string;
  another member's type is unknown. Cpp1 code is read
  at word level: a function of a Cpp1 header, a Cpp1 member function
  defined outside its class only, and a Cpp1 function whose return type
  `auto` deduces are not seen, so a local made from a call of one, other
  than such a member call, is taken to own its data and not to observe,
  also when it returns a `std::weak_ptr`. A function a Cpp1 line
  declares may write through each parameter whose type is a non-const
  lvalue reference, as through an `inout` one; a function of a Cpp1
  header may not be seen to. A type with a pointer member keeps every name its initializer
  mentions unmoved while it is used, which may copy where a move would do.
  The captures of a function expression are followed only for a call of
  the local it initializes, `g(s)`, or of a local initialized by a whole
  such local, `h := g;`: a copy made otherwise (`h = g;`), or a function
  given it, may store its arguments unseen. `std::invoke` and `std::apply`
  call the function named by their first argument, `std::apply(f, std::tie(a, b))`
  as `f(a, b)` for writes, and the bound arguments of `std::bind_front`,
  `std::bind_back` or `std::bind` are the captures of the callable it
  returns, whose function is not followed.
  A function's deduced return `-> _`, or written return type
  `std::function` or another type-erased callable, is a holder when a
  return statement's value, or its expression body, is one by these rules.
  A number argument is taken to be read by value only when it is an
  operand of an operator or each candidate takes it `in` or `copy`; a
  number is a value of known fundamental type (see [Experiments](#experiments)
  for how a type is known) or `@enum` or `@flag_enum` type. Every other
  local made from a name may refer to it, and where the translator does not
  know its type the last use is `cpp2::impl::last_use<decltype(h)>(s)`,
  which the runtime's `cpp2::impl::owner` decides when the Cpp1 compiles
  ([`LANGUAGE.md` "Moves and last use"](LANGUAGE.md#moves-and-last-use)).
  An unknown type owns its data there; the `owning-last-use` experiment
  makes it refer, so a move-only one then needs `move x`.
- **`typeid`** always counts as a use, since its operand is evaluated when
  it is a polymorphic glvalue.
- **Evaluation order.** A name mentioned twice in one statement, a capture
  `x$` beside another mention of `x`, and a fold or pack expansion are not
  moved. Which operand is read after a move depends on types (`m[k] = k`,
  `T{s, s}` into `T(std::string const&, std::string)`).
- **Contracts** never move, so a move-only by-value argument in an assertion
  does not compile.
- **Deduced returns.** In a function whose return type is deduced by
  `decltype`, a returned name is not moved, since `cpp2::move(x)` would
  return a reference.

## Initialization

- **Deferred references.** `uninitialized-reference` applies only to a type
  that is visibly a reference (`cpp1_ref<T>`, `cpp1_rvalue_ref<T>` or an
  alias declared here). A Cpp1 alias of a reference gets the Cpp1 error.
- **One initializer.** A typed `x: T = v` is `T x = cpp2::impl::braced<T>(v);`,
  which copies a `v` of type `T` instead of making it the one element of an
  `std::initializer_list`, only where `T` may visibly have an
  initializer_list constructor: a specialization such as `std::vector<U>`,
  a type declared here that declares one, a type template parameter, a
  `decltype` type, or an alias of one. Elsewhere it is `T x {v};`, so a Cpp1
  class not spelled with template arguments, such as a `J` with
  `J(std::initializer_list<J>)`, makes `v` its one element; `x := v` copies
  it. An assignment `w = (v)` to any target is
  `cpp2::impl::assign_one(w, v)`, which tests the types in Cpp1 and copies a
  `v` of `w`'s type.
- **First assignment of a deferred local.** The construction form is chosen
  by syntax: a braced list is `construct_from` a lambda that returns
  `std::type_identity_t<T>{...}`,
  a value of a `T` spelled as an arithmetic type (a fundamental type, or a
  Cpp2, `<cstdint>` or `<cstddef>` alias) is
  `construct(std::type_identity_t<T>{value})`, and anything else is
  `.construct(value)`. Narrowing and aggregate checks come
  from the Cpp1 compiler.
- **Calls that do not return.** A call ends a path only for a fixed list of
  functions and a function a Cpp1 line of the file declares `[[noreturn]]`
  (LANGUAGE.md, "Every path returns a value"); the attribute of a function
  declared in a header is not visible, so a call of one joins the
  following path. `let-else` counts only `return`, `throw`, `break`,
  `continue` and the fixed list as leaving the block.
- **Returning on every path** is checked without the result type: only a
  function whose result type is written and whose body returns a value
  somewhere, so an alias of `void` or `std::void_t<T>` with an empty body is
  not checked.
- **Default constructibility** of a type (#1071) is not diagnosed.
- **List assignments.** `v = ()` and `v = (a, b)` are `v = T{}` and
  `v = T{a, b}` only for a `v` declared with its type `T`; to a deduced
  local, `d := Box<int>(5);`, they are `d = {}` and `d = {a, b}`, which a
  converting assignment takes (`()` as `0` for one from `int`).

## Safety checks

- **Mixed-sign comparisons.** Every `<`, `<=`, `>`, `>=` lowers to
  `cpp2::impl::cmp_*`, whose `static_assert` rejects mixed-sign operands in
  the Cpp1 compile. The translator reports `mixed-sign-comparison` itself,
  for these and for `==`, `!=` and an `is` test or inspect pattern with a
  value, only when both operands are known integers (a literal of a signed
  type that is not negated compares with either signedness in these
  three). That means an integer literal whose type's signedness does not
  depend on the size of `long` or `std::size_t` (`LANGUAGE.md`), possibly
  parenthesized or negated, or an operand whose type is known, as for
  `use-after-move` below (a name or member written with or deduced
  from a value of known type, `x as T`, a call of a function declared
  here with a written return type, or an element of a standard container),
  that is a fundamental integer type or a
  type alias declared here for one; an unsigned one narrower than `int`, as
  `u8`, compares with either signedness (LANGUAGE.md). An integer literal of type `int` or
  `unsigned int`, possibly negated, is a value of known type, so `n := 0`
  and `m := -1` are `int`s and `h := 0xFFFF'FFFF` an `unsigned int`, as are
  a character literal, of its character type (`c := 'a'` is a `char`,
  `w := U'a'` a `char32_t`), and `true` and `false`, `bool`s, and so
  is a value template parameter declared with a type, as `N` of `<N: int>`. `v.size() >= 3` and a capture `x$` fail only
  in the Cpp1 compile. `char` has no
  known signedness; the other character types are integer types,
  `char8_t`, `char16_t` and `char32_t` unsigned and `wchar_t` signed of no
  known width (LANGUAGE.md).
- **Pointer and string literal comparisons.** `pointer-string-comparison`
  is reported when one operand of a comparison, `is` test or inspect pattern
  is a string literal and the other's type is known to be a pointer. A
  string literal without an interpolation is a pointer to its first
  character (`*const char`, `*const char8_t` for `u8"abc"`), so two string
  literals and a name deduced from one, `p := "abc"`, are compared too.
- **Literal assignments.** `narrowing-assignment` (LANGUAGE.md) is reported
  when the target's type is known as for mixed-sign comparisons, and is a
  fundamental integer type, `char` and `bool` among them, or a
  floating-point type (for a floating-point literal), or a type alias declared here for one; a value
  that may fit is checked only against a type of known width. A returned
  literal is checked against a declared result type, a default argument
  against its parameter's type, `T(300)` or `(300).T()` against the type
  `T` as written, and an argument against the type of its
  parameter when `known_types::callees` finds only one function of this
  translation unit and no Cpp1 code may declare another.
- **Temporaries held by views.** `dangling-view` (LANGUAGE.md) applies
  where the temporary's type is visible and is a class other than a
  standard view (`owning_class`, which `in_passes_by_reference` finds a
  class) or a type declared here whose data members and bases are all
  pointers, references or views (`known_types::view_class`): a
  construction whose type is written as one or an alias of one, a call
  whose `known_types::callees` are only functions of this translation
  unit, each returning one by value, a standard call whose new
  string, path or smart pointer result `known_types::returned_object`
  knows (`std::to_string`, `std::format`, `substr` of a standard string,
  the strings and decompositions of a `std::filesystem::path`), a call of
  an object whose type `known_types::type_of` finds is a standard function
  wrapper or a pointer to a function that returns one by value,
  `s.substr(1)` of such a string, a `+` with an operand of known string
  type, or a `/` with an operand of known path type. Another call of Cpp1
  code is not checked, nor is the pointee of a `std::shared_ptr` other
  than one that `known_types::allocation` makes. A part of the temporary
  (`is_object_part`) is checked as the temporary, unless
  `known_types::type_of` finds it a view or a pointer. The holder of the
  temporary is a view, a `std::optional` of one, or a `std::variant`
  with an alternative of one and none of an owning standard type
  (`known_types::is_owning_standard`); the holder of a view of it is any
  object whose type is not, as the translator reads the written type, a
  standard string, container or path, a `std::optional` of one, or a
  `std::variant` with an alternative of one and none of a view type or a
  pointer. An insertion is checked
  when `known_types::type_of` finds the container's standard type, and an
  element of a `std::pair` or `std::tuple` whose type is written, or of a
  `@struct` type that `scope_model` finds declared here, a specialization's
  with its written arguments substituted.
- **Division by zero.** Every `/` and `%` denominator is
  `CPP2_ASSERT_NOT_ZERO_OP(CPP2_TYPEOF(numerator), op, denominator)`
  (`_LITERAL_OP` for a decimal literal), which checks
  only integral operands when the Cpp1 is compiled. The numerator is
  everything before the operator, so `x / i / 0` with a `double x` is not
  checked. A divisor that is the literal 0 is `division-by-zero` when the
  numerator is a single operand whose type is known as for mixed-sign
  comparisons, and is a fundamental integer type or a type alias declared
  here for one.
- **Pointers.** Null initialization and assignment, and pointer arithmetic,
  are checked for names declared `*T`, or with a type alias declared here
  that names one, `P` or `Q<int>` for `P: type == *int` or `Q: <T> type == *T`
  (not `decltype(q)`), or deduced (`q := v`, `q: _ = v`, `q: const _ = v` or
  a function's result type `-> _` from its first returned value) from a `v`
  that is a pointer-valued name, qualified or not, call or member `s.p` or
  `this.p`, possibly dereferenced, or any postfix expression ending in `&`,
  as `this&` or `v[0]&`, also in grouping parentheses, or a value whose type
  is written: a typed value `:*T = x&`, `unchecked_cast<*T>(v)`, `v as *T`
  for a postfix expression `v`, or `inspect v -> *T { ... }`, or from a string
  literal without an interpolation or a suffix, an array, as `p := "abc"`
  is a `*const char` (`*const char8_t` for `u8"abc"`); arithmetic on
  such a value itself, `(:*T = x&) + 1` or `unchecked_cast<*T>(v)[0]`, is
  checked too. Names are found by scope lookup,
  and for `*T` data members, and calls of a member function that returns
  one and has no overloads, reached through `this` or an object of a type
  declared here, found by scope lookup (`A::S`, `const S`, `T<int>` and an
  alias of one name `S` and `T`, unless a Cpp1 line holds `T`'s name),
  each also in grouping parentheses or dereferenced to a
  pointer (`pp*` for `pp: **int`), and for calls of a function without
  overloads that returns a pointer, since overload resolution is not
  followed: not of one whose name a Cpp1 line holds, or to whose overload
  set a using-directive of a namespace not declared here may add one. A call through a function pointer, declared or
  deduced from a function or from such a pointer (`fp := g&`), gives the
  function's result type, also through its dereference, `fp*()` or
  `(fp*)(args)`, which is the function. A `+` or `-` whose other operand is a name of a named type,
  declared or deduced as above (`u := :std::string = "x"`), that is not a
  `<cstdint>` integer, such as `std::string`, or that is a string literal
  with an interpolation, a `std::string`, as in `p + "(x)$"`, is an
  operator call, so `p + i` for an `i` of an integer alias declared elsewhere
  is not checked. A pointer after `+` is checked only after an integer
  literal or a name visibly not of class type: a generic parameter or a local
  deduced from anything but an integer, character or `bool` literal or a value of written type
  may be a `std::string`, so
  `s + p` is not checked. A pointer from a Cpp1 call or a member of a Cpp1 type is
  not checked.
- **Null dereference.** `p*` stays a run-time `assert_not_null`, since writes
  from Cpp1 code, containers and smart pointers cannot be followed.
- **`type-as-operand`** recognizes only fundamental type names.

## Calls and lookup

- **UFCS.** `x.f(args)` lowers to `CPP2_UFCS(f)(x)(args)`, so the Cpp1
  compiler chooses the member or the free function, also through a UFCS
  function object outside function bodies. A call in a type's `decltype`
  or a template's `requires` clause that calls no function object
  (`x.f<T>()`), a call named after the object it
  initializes or, in a function expression, after a local of an enclosing
  function, and calls in metafunction-generated members, are member calls. A support name, a fundamental alias and `unique.new<T>()` are
  called as elsewhere there, and so is a qualified call `x.N::f()`, except
  in a type's `decltype`, which is rendered without lookup, where it is the
  member call `x.N::f()`. A receiver's declared type, for the free call
  of a fundamental receiver and the fallback of a member-hidden function,
  is that of the object or parameter it names, also through parentheses, a
  capture `o$`, a dereference `p*`, the type `p` points to, and a data
  member `a.m`, `this.m` or `that.m` of a type declared here; for one
  without a declared type, a deduced local such as `p := o`, a range-for
  parameter or an element `a[i]`, the type known as for `use-after-move`
  below. The fallback of a receiver of unknown type calls the
  member-hidden function when exactly one named namespace declares a
  function of that name.
  `inout-last-use` and the exclusivity check do not report
  `x.f()` for `x` of a type other than a fundamental or pointer type or one
  declared here with bases declared here, or an alias of one, which may have
  a member `f` they cannot see, nor one whose `f` is a data member, such as
  a `std::function`, which may call any function, nor a call of a namespace function whose name a Cpp1 line or
  directive holds, which may declare another overload.
- **Qualified UFCS.** `x.N::f(args)` is the free call `N::f(x, args)`,
  unless `N::f` is a function with a `this` parameter of a type declared
  here, or `N` is a base of the enclosing type or a class whose `f` is not
  declared here, a standard string, container, smart pointer, path or view among
  them (overloads with and without
  `this` give `CPP2_UFCS(N::f)`, which tries both). Another type from Cpp1 code
  gets the free call. GCC and Clang each
  reject one of the two spellings before choosing, so both cannot be
  emitted.
- **Lookup** finds the first declaration in the innermost scope that has one,
  as Cpp1 does: a type's scope includes its bases declared here, directly or
  through an alias, their template arguments ignored, and of a base with
  template arguments in a template only the data members and functions, which
  are reached through `this->`; an unqualified name in a type with a base
  of Cpp1 code, which may declare it, also a type, finds nothing known, as
  does a name that Cpp1 namespace braces declare in a namespace that lookup
  reaches before it finds the name, `namespace N { int f(int); }` for `f`
  in a Cpp2 `N` that does not declare it, which hides an outer Cpp2 `f`,
  or names of a Cpp1 namespace that a Cpp1 using-directive in such braces
  names, as if declared in `N` (Cpp1 makes them visible from `N` as
  declared in the nearest namespace that encloses both), or a name whose
  declarations in a namespace differ in kind across the branches of one
  `#if` group; a
  namespace that a Cpp2 using-directive names
  is searched where Cpp1 searches it, its functions joining the overload set
  of the namespace where its names are visible, as a using-declaration's join
  its scope's, and the name before `::` finds only a namespace or a type,
  through an alias of one (of a specialization, `B: type == B_t<int>`, the
  template's members). `x.m` resolves only through `this` or an object whose
  declared type names a Cpp2 type or an alias of one, other than a
  specialization of a template whose name a Cpp1 line holds, which may
  specialize it with other members (`template<> class B<int>`). For a call's
  candidates, argument-dependent lookup searches the namespace of an
  argument of a type declared here without bases or template arguments,
  for a standard type `std::T<args>` those of its template arguments, as
  `std` holds no function of this program, and every namespace for an
  argument of another type that is not fundamental,
  unless ordinary lookup finds no function here. In a member function of a
  type with a base neither declared here nor dependent, which Cpp1 lookup
  searches, an unqualified name found outside the type may name a member of
  that base, so its type and its callees are unknown, as are the callees of
  an unqualified call whose overload set a using-declaration of a name not
  declared here or a using-directive of a namespace not declared here may
  add functions of Cpp1 code to. Overloads, other ADL, members
  of other bases and Cpp1 declarations, a Cpp1 `using namespace` line
  included, are not modeled.
- **Bit-fields.** Which Cpp1 members are bit-fields is not known. The
  runtime functions behind `as`, `is`, a mixed-sign comparison, a checked
  subscript and a formatted interpolation take their operands as `auto&&`,
  and a non-const reference cannot bind a bit-field, so `x.a as i64`,
  `x.b < n`, `v[x.a]` and `(x.b:>3)$` on a bit-field of a modifiable `x`
  do not compile, as upstream. Through a `const` object, such as an `in`
  parameter, they compile. Copy the member first, `a: int = x.a;`.
- **Named arguments and by-name parameters** are not provided. They need the
  callee's signature and would stop working for overloaded or Cpp1
  functions.
- **Standard headers** are inferred from a fixed table of library names.

## Parameters, returns and templates

- **Typed `in`.** A type is `cpp2::impl::in<T>`, which chooses by-value or
  `const&` in Cpp1, unless it names a template parameter of the function,
  which `in<T>` would make non-deducible, or for a constructor of its class,
  so class template argument deduction sees it: then it is `T const&`, and a
  deduced one is `auto const&`. No copy-cost analysis is made; `in_ref` asks
  for a reference.
- **`typename`** is added to a qualified name whose first component is an
  enclosing template type parameter or a nested type of an enclosing
  template, with or without template arguments, or whose scope has template arguments
  naming one. A member of a dependent base, or a name dependent only through
  a Cpp1 alias, needs `type T::member`.
- **Members of a dependent base** are found by their name in a base declared
  in this translation unit; one of a Cpp1 base or of a template parameter
  base, such as `size()` with `this: std::vector<T>`, needs `this.size()`.
- **Typed `forward` parameters and typed packs** emit a
  `std::is_convertible_v` constraint. The checks read such a parameter as
  of the type it is declared with, though each argument keeps its own type:
  `xs < n` for `xs...: unsigned` and an `int` `n` is a mixed signed/unsigned
  comparison even when the arguments are `int`s. A pack whose type expands a template
  parameter pack, of the function or, outside `forward` and assignments, of
  an enclosing class, is a Cpp1 pack expansion instead, `Ts const& ...xs`
  (an `in` pack of an enclosing class's pack in a member function other than
  a constructor is `cpp2::impl::in<Ts> ...xs`, as a single `in` parameter
  is). A deduced `move` parameter is `cpp2::not_lvalue_reference auto&& x`,
  or gets `requires (cpp2::not_lvalue_reference<T>)` for a template or
  invented type `T` (`<decltype(xs)>` for a typed pack). A deduced default
  is a defaulted template argument `std::remove_cvref_t<decltype(value)>`,
  below one `std::remove_cv_t<std::remove_pointer_t<...>>` for each `*` in
  `*_`.
- **Constrained parameters** are `C auto` for `in`, `copy` and `inout`, so
  Cpp1 orders overloads by subsumption; a `move` or `forward` one, since
  `C auto&&` would check `C<T&>`, and one with an operator constraint take an
  invented template parameter that the `requires` clause constrains.
- **Forwarding returns.** What a return refers into is found syntactically:
  its leading name, followed through member accesses, subscripts, calls,
  postfix operators, `as` casts and `move` and `forward`, up to a postfix `*`. `-> forward T` and
  `-> forward_ref _` reject returns into locals and `copy`/`move`/`in`
  parameters. `return s[0];` for a local `std::span` is rejected though the
  element outlives the function, and a pointer to a local reached through
  `p*` is accepted, as is a deduced statement or range parameter bound to a
  temporary, `(e := x + 1)` or `for make() do (e)`, which is taken to refer
  into what its initializer or range names. A local reference bound through
  a pointer, `r: cpp1_ref<int> = p*;`, names nothing, so returning it is
  rejected. `-> forward _` and expression bodies emit
  `static_assert(!std::is_reference_v<decltype(expr)>)` for a return into a
  local or a `copy` or `move` parameter, so the Cpp1 compiler decides. A
  returned address `x&` is checked by the same rules as a `-> forward T`
  return, whatever the return type. Two rules use known types: an iterator
  or pointer `c.begin()`, `c.find(k)`, `c.data()`, `c.c_str()` or `p.get()` points into `c` only
  where `c` is known to be of a standard string or container type, and a
  returned view (a result of a view type) of a name views a local only
  where the name is known to be of such a type; another name is
  followed through its initializer instead.
- **Comparison return types** are checked by spelling: `==` to `>=` return
  `bool`, and `<=>` returns a `std::` ordering category spelled as such, or
  deduces.
- **Concepts.** For a concept declared here, the translator checks that it
  is a concept, that its first parameter is a type and the argument count.
  Satisfaction, and constraints naming Cpp1 concepts, are left to Cpp1.
- **Checks left to the Cpp1 compiler.** A default followed by a parameter
  without one, a template `main`, a `requires` clause on a non-template
  function, a shadowed template parameter, a fold or `sizeof...` over a
  non-pack and an unexpanded pack are reported clearly by Cpp1.
- **Fixed-width aliases.** `i64` and `u64` are `std::int64_t` and
  `std::uint64_t`, whose fundamental types differ between platforms. A
  qualified `my::u16` is not an alias.

## Function expressions

- **`mutable` when a capture may change.** A call of a capture or of a
  member function on it (`rng$()`, `s$.get()`) cannot be told const from
  non-const without the capture's type, so it counts as a change; of the
  standard library, a short list of members of strings, containers and
  views that read their object (`v$.size()`, `v$.front()` that is only
  read) is known. So does
  passing it to a call unless every candidate is a Cpp2 function of this
  translation unit, which no Cpp1 code may overload, taking it `in` or
  `copy` (`std::size(v$)` counts), initializing from it an object of a
  type that may refer to it (any but a deduced, fundamental or pointer type
  or a callee's type parameter: `std::string` counts, as `std::span<int>`
  must) or assigning it to an object known to have one, and every other use the rule in
  LANGUAGE.md ("A function expression is `mutable` only when ...") does not
  know to be a read; the function expression is then `mutable`. A capture
  of a name the enclosing function sees as const changes only where the
  body writes it, whatever its type.
- **Calls through a function expression** see its parameters when it is
  called where it appears or through an object of a deduced type that it
  initializes, `f := :(inout t: T) = ...`. Through any other object, as
  `f: std::function<void(T&)> = ...` or a copy `g := f;`, a last-use argument
  to its `inout` parameter is moved (see "Callee parameters are known in part").

## `is`, `as` and `inspect`

- **Type subjects.** `T is X` is a compile-time query only when `T` is
  visibly a type: a template type parameter, a fundamental type, or a type
  declared here (or an alias of one), or a type-id marked `type`. Any other
  subject is a value, so
  `std::string is X` asks about a value.
- **Concepts after `is`.** `x is C` is `C<CPP2_TYPEOF(x)>` only for a concept
  declared here. A Cpp1 concept such as `std::integral` is read as a type or
  template and does not compile there; constrain a parameter instead.
- **Value or type after `is`** is syntactic: a parenthesized operand, a
  literal, a function expression, or one starting with `-`, `+` or `!` is a
  value, and anything else is a type-id, so a variable is written `x is (y)`.
- **Alternatives.** Each `inspect` alternative is guarded by
  `if constexpr`, which tests that its pattern can match a subject of the
  subject's type (its `is` test is not statically `std::false_type`), so a
  generic `inspect` leaves out the alternatives whose patterns cannot
  apply, with their guards and values. An alternative whose pattern can
  apply and whose value does not initialize the result type as `:T = value`
  does is a compile error, a `static_assert` where the value holds no
  function expression or for-comprehension (LANGUAGE.md,
  "`inspect` result type").

## Metafunctions

- **`@union`** with a move-only alternative keeps its copy members, since
  constraining them on copyability would work only in template unions.
- **Postfix `++`/`--`** counterparts are generated unless reflection sees a
  deleted copy constructor on a type declared here.
- **`@enum` values** must fit the underlying type, computed from literals.
  The underlying type is read from its spelling: a name other than `f32` or
  `f64`, or a `decltype`, may be an integer type, so it is left to Cpp1.
- **Generated assignments.** A written assignment from a converting
  constructor's type is found by the Cpp1 spelling of the type, so
  `x: ::std::string` and `x: std::string` differ, and `that` is required for
  a parameter spelled with the type's own name, not for `Outer::X` or an
  alias of it; each such pair is left to the Cpp1 compiler's redeclaration
  error.
- **Members a generated assignment sets.** `generated-assignment-member`
  reports a member whose type is spelled `const T`, `cpp1_ref<T>` or
  `cpp1_rvalue_ref<T>`, or names an alias declared here of one; through a
  Cpp1 alias or a type template parameter the member gets the Cpp1 error,
  or for a reference is assigned through. A member set from a one-value default
  `m: M = (x)` is assigned `x` or `M{x}` as `std::is_assignable_v` decides
  in the Cpp1 compile (`cpp2::impl::assign_braced`).

## Declaration order

- **Declaration and definition order** follow the names that signatures,
  defaults and `requires` clauses mention, and words in Cpp1 lines. A
  function whose signature names, by the first part of a name, a word of
  a Cpp1 line or directive before it (after the leading lines), or that
  follows an `#include` or import there and names anything not declared in
  Cpp2, follows that line, since it may declare it; so does a
  type whose template head, `requires` clause or template parameter
  defaults name such a word, and a concept that names one or such a
  concept. A Cpp1 keyword, such as `sizeof`, never counts, and `std`
  counts only after an `#include` or import. A name that a
  macro declares without spelling it, or a Cpp1 declaration in a Cpp2
  namespace, is not seen.
- **Type definitions** are ordered by bases and data members held whole, not
  through a pointer or a template argument other than one of a standard
  holder or of a type template of the program that holds that parameter
  whole, found by the template's name; a nested type that holds its
  enclosing type so is defined after it.
- **Deduced return types.** A definition waits for a later function with a
  deduced return type that it may call, found by the function's name in its
  text, unless lookup finds each use of the name in its source to be a
  local, parameter or data member, and by an operator's token in its
  source: `-` in `n - 1` but not in `->`, `[` for `[]`, a `(` after an
  operand for `()`, `!=` also for `==`, and each relation also for `<=>`.
  Only definitions move: a default argument, a data member's initializer or
  a `decltype` that calls a later deduced function stays an error. Moving that
  function's definition ahead would rely on the same name matching, and a
  member `size` and a free `size` would look alike, so it could reorder code
  that compiles today.
- **Constants defined after the types.** A constant or constexpr function
  names a definition emitted after the types by what lookup finds for each
  name, else by the name, a constructor by its type's name and an operator
  by its token, as above, but for the `==` that declares it. A name after
  `x.` is a member when `x` is `this`, or a data member, parameter or local
  declared with a type of this translation unit that has a member of that
  name (`inner.size()`, `b.inner.size()`), else it is matched by name.
- **Moving a constant or a type ahead** of an earlier use follows the names
  in their Cpp1 text. A constant's own name there, and the name of a
  type's own member (not a nested type's) in the type, name that declaration or member unless qualified other
  than by a type, as `::k` or `n::k` and not `t::k`, so a constant `k` and a
  member `t::k` do not pull a same-named constant in another namespace.
- **Namespace-scope objects** need a declared type unless they are `==`
  constants (`namespace-scope-object-requires-type`), since a deduced type cannot be declared before its definition.

## Parsing without lookup

- **`<`.** `>=` and `>>=` after `<` are operators, since a template cannot
  be told from a comparison.
- **`*` and `&` in template arguments.** `std::vector<Foo*>` is
  `postfix-star-in-template-argument`, since `Foo` may be a type or a value.
  `|` and `&` in a template argument are Cpp1 operators unless the argument
  is marked `type`. An argument spelled with a leading `*`, `const` or `type`
  is a type.
- **`sizeof`, `alignof` and `typeid`** take a Cpp2 type-id only when the
  argument begins with `*` or `const`.
- **Binary folds.** Which operand of `(init op ... op pack)` is the pack is
  not checked.
- **Cpp2 nested in a Cpp1 body** is left to the Cpp1 compiler, since it
  cannot be told from a label.

## Experiments

The opt-in experiments ([EXPERIMENTS.md](EXPERIMENTS.md)) rely on what is
known in this translation unit:

- `use-after-move` follows only names whose type is known not to be a
  scalar. That means written, or deduced from a literal without a
  user-defined suffix (`"ab"s` and `5_km` may be of any type), `:T = v`, `x as T`,
  a constructor of a type declared here, an enumerator, of its `@enum` or
  `@flag_enum` type, a call of a function declared here
  with a written return type that its overloads viable for the call share,
  or a name, qualified name (`E::a`) or member of known type, and an element `x[i]`, `x.at(i)`,
  `x.front()` or `x.back()` of `x` of a known standard string, string
  view, sequence (but `std::vector<bool>`) or map (`[]` and `at`, the
  mapped type), `new<T>(...)`, `unique.new<T>(...)` and
  `std::make_unique<T>(...)`, a `std::unique_ptr<T>`, `shared.new<T>(...)`
  and `std::make_shared<T>(...)`, a `std::shared_ptr<T>`,
  `p.get()` of one, a `*T`, `std::make_optional(x)` of `x` of known type
  `T`, a `std::optional<T>`, `std::ref(x)` and `std::cref(x)` of `x` of
  known type `T`, a `std::reference_wrapper<T>` and a
  `std::reference_wrapper<const T>`, `r.get()` of a
  `std::reference_wrapper<T>`, a `T`, and the value `o*` of a known
  `std::optional<T>`, `std::expected<T, E>` or smart pointer, and
  `o.value()` and `o?` (experiment `try-operator`) of an optional or
  expected, a `T`. A call of a function
  with named return values is of its result struct `f_ret`, or of the one
  value's type, and a member of that struct of the value's type. A local
  deduced from a whole name, `y := x`, is of `x`'s type however long a
  chain of such locals is. A member
  typed by a type parameter `T` of a class template declared here is of
  the type that the object's specialization gives for `T`: `o.text` of
  `o: rec<std::string>` for `rec: <T> type = { text: T; }` is a
  `std::string`, and `T` inside a member's type is replaced in the same
  way, `items: std::vector<T>` being a `std::vector<std::string>`, when
  each name of the argument finds the same declaration where the template
  is declared, where the member type's other names are looked up. A call
  of an object of a `std::function`, `std::move_only_function` or
  `std::copyable_function` type, or of a pointer to a function, is of its
  function type's result type. An
  `inspect` is of its written result type. `std::get<T>(x)` is a `T` and
  `std::get_if<T>(p)` a `*T`; `std::get<i>(x)` is element `i` of a known
  `std::pair`, `std::tuple`, `std::variant` or `std::array`, and
  `std::get_if<i>(p)` a pointer to one of a known `*std::variant`;
  `first` and `second` of a known `std::pair<A, B>` are an `A` and a `B`;
  `begin`, `end` and their `c`, `r` and `cr` kin, `find`, `lower_bound`,
  `upper_bound` and `emplace` of a known standard sequence or associative
  container are its iterator type `C::iterator` (or `const_iterator`,
  `reverse_iterator`, `const_reverse_iterator`), and a set's or map's
  `emplace` with unique keys a `std::pair` of one and a `bool`; `it*` of
  such an iterator is the element type, a map's `std::pair<const K, V>`
  (but not of a `std::vector<bool>`). Argument-dependent lookup may find
  `std`'s algorithms for an iterator, so an unqualified call with one is
  not known;
  `std::any_cast<T>(a)` of an `a` of known type is a `T`, or a `*T` when
  `a` is a pointer. `std::to_string`, `cpp2::to_string` and `std::format`
  are `std::string`s, and `s.substr(...)` of a standard string `s` is of
  `s`'s type. Of a `std::filesystem::path` `p`, also named through a type
  or namespace alias, `p.filename()`, `p.stem()`, `p.extension()`,
  `p.parent_path()`, the other `root_`/`relative_path` decompositions and
  the `lexically_` operations are `std::filesystem::path`s, and
  `p.string()` and its kin, also `generic_`, are standard strings. A built-in operator, `std::max`, `std::min` and a
  `<cmath>` function over operands of known arithmetic type, also one
  written unqualified, `sin(x)`, that no Cpp2 declaration or Cpp1 line of
  the file names, and
  `std::size`, `std::ssize`, `std::distance`, `std::count` and `std::stoi`
  and its kin, and `v.size()` and `v.ssize()` of a `v` of a standard type,
  also written unqualified, `ssize(v)`, when no Cpp2 declaration or Cpp1
  line of the file names it, or of `main`'s `args`, a `cpp2::args`,
  are of an arithmetic type whose name is not known, so the
  checks that need the name, as `mixed-sign-comparison`, skip them, as they
  do a floating literal; a comparison is a `bool`. `cpp2::taylor<R, N>(...)`
  is a Taylor series, and its members `add`, `sub`, `div`, `sqrt`, `log`,
  `exp` and `mul` with a series of the same type give its type, `get` its
  `R`. A call of a namespace function is not
  known when a Cpp1 line holds its name, which may declare another
  overload, or a using-declaration or using-directive of Cpp1 code's names
  may add one (also a Cpp1 line's `using namespace std;` outside Cpp1
  braces, which applies to the whole file), nor when it is unqualified and an argument's type may be of
  another namespace, whose functions of Cpp1 code argument-dependent lookup
  may find, as `std::distance` for iterators. Range-for and destructuring know only standard containers, `std::pair` and
  `std::tuple`. A standard type named through a namespace alias of `std`
  or of a namespace in it, `n::vector<int>` for `n: namespace == std`, also
  in a template argument or a function type, `std::optional<n::mutex>`, is
  that type wherever the checks recognize standard types, and so are
  `n::string(...)`, `n::to_string(x)`, `n::format(f, x)`,
  `n::get<i>(t)`, `n::make_unique<T>(...)`, `n::make_shared<T>(...)`,
  `n::invoke(f, x)` and `n::apply(f, t)`. `std::getline(in, line)` counts as a read.
- `linear`, `exclusivity` and `move-only-to-known-callees` see the passing
  styles of functions declared here and skip calls they cannot resolve,
  including UFCS calls on library types. Overloads must agree.
- `sealed` and `patterns` check exhaustiveness only for a subject declared
  with a sealed, `@adt` or `@enum` type (or `p*` of a `*T`,
  `std::unique_ptr<T>` or `std::shared_ptr<T>` of one, or an alias of
  such a pointer), so a subject reached
  through another smart pointer or an iterator needs `is _`. They compare the template arguments of a class
  template `@adt` by spelling: `is Opt<int>::some` covers no case of an
  `Opt<std::int32_t>`, and a subject declared with an alias of a
  specialization, `IntOpt` for `Opt<int>`, needs `is _`.
- `newtype`, `delegate`, `given` and `try-operator` match declared types by
  spelling. `delegate` forwards only members of a non-template type declared
  here. `try-operator` leaves the failure conversion to Cpp1.
- `trait` checks satisfaction and the archetype with Cpp1 `static_assert`s.
- `condition-bindings`: a binding is `auto&&`, so `use-after-move` and
  `linear` do not track moves out of it.
