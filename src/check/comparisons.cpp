// `check_comparisons`: comparisons, literal conversions, division by zero and
// the operands of `is` and `as`.

#include "safety_detail.hpp"

namespace cppfront_nextgen::safety_detail {

namespace {

// A fundamental integer type: whether it is signed, and its width in bits
// for a 16-bit `short`, 32-bit `int` and 64-bit `long long`, or 0 when it
// depends on the platform, as for `long`, `std::size_t` and `wchar_t`.
struct integer_type final {
    bool is_signed = false;
    int bits = 0;
};

// The fundamental integer type `type`, also a character type other than
// `char`, whose signedness is implementation-defined; nullopt for any other
// type. `wchar_t` is signed, as on Linux; where it is unsigned it is
// narrower than `int`, which compares with either signedness.
auto integer_type_of(const type_id& type) -> std::optional<integer_type> {
    static const auto types = std::unordered_map<std::string_view, integer_type>{
        {"i8", {true, 8}}, {"i16", {true, 16}}, {"i32", {true, 32}}, {"i64", {true, 64}},
        {"short", {true, 16}}, {"int", {true, 32}}, {"long", {true, 0}},
        {"longlong", {true, 64}}, {"_schar", {true, 8}}, {"signed char", {true, 8}},
        {"long long", {true, 64}}, {"std::int8_t", {true, 8}}, {"std::int16_t", {true, 16}},
        {"std::int32_t", {true, 32}}, {"std::int64_t", {true, 64}},
        {"std::ptrdiff_t", {true, 0}}, {"std::intmax_t", {true, 0}},
        {"std::intptr_t", {true, 0}},
        {"u8", {false, 8}}, {"u16", {false, 16}}, {"u32", {false, 32}}, {"u64", {false, 64}},
        {"ushort", {false, 16}}, {"uint", {false, 32}}, {"ulong", {false, 0}},
        {"ulonglong", {false, 64}}, {"_uchar", {false, 8}}, {"unsigned", {false, 32}},
        {"unsigned char", {false, 8}}, {"unsigned short", {false, 16}},
        {"unsigned int", {false, 32}}, {"unsigned long", {false, 0}},
        {"unsigned long long", {false, 64}}, {"size_t", {false, 0}},
        {"std::size_t", {false, 0}}, {"std::uint8_t", {false, 8}},
        {"std::uint16_t", {false, 16}}, {"std::uint32_t", {false, 32}},
        {"std::uint64_t", {false, 64}}, {"std::uintmax_t", {false, 0}},
        {"std::uintptr_t", {false, 0}},
        {"char8_t", {false, 8}}, {"char16_t", {false, 16}}, {"char32_t", {false, 32}},
        {"wchar_t", {true, 0}},
    };
    const auto* core = &type;
    while (core->kind == type_kind::constant && !core->children.empty()) {
        core = &core->children.front();
    }
    const auto found = types.find(core->text);
    if (found == types.end()) return std::nullopt;
    return found->second;
}

// Whether `type` is the fundamental type `name`, possibly const.
auto is_fundamental(const type_id& type, std::string_view name) -> bool {
    const auto* core = &type;
    while (core->kind == type_kind::constant && !core->children.empty()) {
        core = &core->children.front();
    }
    return core->kind == type_kind::fundamental && core->text == name;
}

// The magnitude from which a value rounds to infinity in the floating-point
// type `type`, and the type's greatest finite value as text; nullopt for
// any other type.
struct floating_range {
    long double overflow = 0;
    std::string greatest;
};
auto floating_range_of(const type_id& type) -> std::optional<floating_range> {
    const auto range = [](auto value) {
        using limits = std::numeric_limits<decltype(value)>;
        // Halfway between the greatest value and the next power of two; in
        // `long double` itself this is infinity.
        const auto overflow = std::ldexp(1.0L - std::ldexp(1.0L, -(limits::digits + 1)),
                                         limits::max_exponent);
        char buffer[64];
        const auto written = std::to_chars(buffer, buffer + sizeof buffer, limits::max());
        return floating_range{overflow, std::string(buffer, written.ptr)};
    };
    if (is_fundamental(type, "float")) return range(0.0f);
    if (is_fundamental(type, "double")) return range(0.0);
    if (is_fundamental(type, "long double") || is_fundamental(type, "longdouble")) {
        return range(0.0L);
    }
    return std::nullopt;
}

// The magnitude of the floating-point literal `token`, infinity when it
// exceeds `long double`'s range.
auto floating_literal_magnitude(std::string_view token) -> long double {
    auto digits = std::string{};
    for (const auto character : token) {
        if (character != '\'') digits += character;
    }
    return std::fabs(std::strtold(digits.c_str(), nullptr));
}

}  // namespace

// Whether a fundamental integer type is signed; nullopt for any other type.
auto integer_signedness(const type_id& type) -> std::optional<bool> {
    const auto found = integer_type_of(type);
    return found ? std::optional{found->is_signed} : std::nullopt;
}

namespace {

// safety.md: `<`, `<=`, `>` and `>=` reject signed/unsigned integer operands,
// and so do `==`, `!=` and an `is` test or inspect pattern with a value.
// An operand's signedness is known for an unqualified name declared with an
// integer type and for an integer literal; `cpp2::impl::cmp_*` rejects the rest
// in the Cpp1 compile. A literal of a signed type without a `-` compares with
// either signedness in an equality, and with experiment
// `nonnegative-literal-comparisons` in every comparison. With
// experiment `newtype`, also `x as T` from one distinct value type to another.
class comparison_checker final {
public:
    comparison_checker(const known_types& types, bool check_signedness,
                       const experiment_set& experiments,
                       const std::map<symbol_id, std::string>& distinct_types,
                       std::vector<diagnostic>& diagnostics)
        : types_{types}, scopes_{types.scopes()}, check_signedness_{check_signedness},
          literals_either_sign_{experiments.enabled("nonnegative-literal-comparisons")},
          distinct_types_{distinct_types}, diagnostics_{diagnostics} {}

    // With `unchecked`, inside an `unsafe` block, as with `-no-comparison-checks`,
    // a mixed-sign comparison is not rejected.
    auto check(const parsed_expression& text, source_span span, scope_point point,
               bool unchecked) -> void {
        const auto saved = std::exchange(check_signedness_, check_signedness_ && !unchecked);
        located_ = &text;
        check(text.tree(), text.tree().root, span, point);
        located_ = nullptr;
        check_signedness_ = saved;
    }

    // `text`, the whole value returned from a function or a parameter's
    // default argument, initializes `target` of the type `type` written at
    // `type_point` (`check_literal_conversion`).
    auto check_initializer(const parsed_expression& text, const type_id& type,
                           scope_point type_point, bool returned, const std::string& target,
                           source_span span) -> void {
        const auto* value = whole_expression(text.tree());
        if (value == nullptr) return;
        located_ = &text;
        check_literal_conversion(text.tree(), *value, type, type_point, target,
                                 (returned ? "returning it as " : "passing it to ") + target,
                                 returned ? "return" : "pass", span);
        located_ = nullptr;
    }

private:
    // `equality`: for `==`, `!=` and `is`, which a literal of a signed type,
    // being non-negative, satisfies with either signedness.
    auto signedness(const expression_text& text, const expression& operand,
                    scope_point point, bool equality) const -> std::optional<bool> {
        // A negated literal, `-1`, has the literal's signedness, and is
        // signed or unsigned with every experiment.
        const auto& written = ungrouped(text.tokens, operand);
        const auto negated = written.kind == expression_kind::prefix &&
            text.tokens[written.op].text == "-" && written.children.size() == 1 &&
            ungrouped(text.tokens, written.children.front()).kind == expression_kind::literal;
        const auto& node = negated ? ungrouped(text.tokens, written.children.front()) : written;
        const auto& value = text.tokens[node.first];
        if (node.kind == expression_kind::literal && node.last == node.first + 1 &&
            value.kind == expression_token_kind::number) {
            // A floating or user-defined literal is not an integer literal.
            const auto signed_literal = detail::integer_literal_signedness(value.text);
            if (!signed_literal) return std::nullopt;
            if (*signed_literal && (literals_either_sign_ || equality) && !negated) {
                return std::nullopt;
            }
            return *signed_literal;
        }
        if (negated) return std::nullopt;
        const auto type = types_.type_of(text, node, point);
        if (!type) return std::nullopt;
        // An unsigned type narrower than `int` promotes to `int`, whose
        // non-negative value compares with either signedness.
        const auto known = integer_type_of(unaliased(type->type, scopes_, type->point));
        if (!known || (!known->is_signed && known->bits > 0 && known->bits < 32)) {
            return std::nullopt;
        }
        return known->is_signed;
    }

    // `member`: `node` is the name after `x.`.
    auto check(const expression_text& text, const expression& node, source_span span,
               scope_point point, bool member = false) -> void {
        if (node.kind == expression_kind::binary && node.children.size() > 1) {
            auto kinds = std::string{};
            for (auto index = std::size_t{1}; index < node.children.size(); ++index) {
                const auto op = binary_operator(text.tokens, node, index);
                kinds += comparison_kind(op);
                if (check_signedness_ && kinds.back() != '\0') {
                    check_signedness(text, node.children[index - 1], node.children[index], op,
                                     span, point);
                }
                if (kinds.back() != '\0') {
                    check_address_comparison(text, node.children[index - 1],
                                             node.children[index], span, point);
                }
                if (index == 1) {
                    check_zero_divisor(text, op, node.children[0], node.children[1], span, point);
                }
            }
            const auto has = [&](char kind) { return kinds.find(kind) != std::string::npos; };
            const auto* message = kinds.size() < 2 ? nullptr
                : has('n') ? "!= comparisons cannot appear in a comparison chain"
                : kinds.find_first_not_of(kinds.front()) != std::string::npos
                ? "a comparison chain must be all < and <=, all > and >=, or all ==" : nullptr;
            if (!has('\0') && message != nullptr) {
                diagnostics_.push_back({"comparison-chain", diagnostic_severity::error,
                    span_of(node.first, span),
                    message});
            }
        }
        // `(xs < ...)` and `(xs == ...)` compare the `bool` result of one
        // comparison with the next element, which is no comparison chain.
        if (node.kind == expression_kind::fold && !node.children.empty()) {
            const auto left = node.op < node.children.front().first;
            const auto at = left ? node.op + 1 : node.children.front().last;
            auto op = std::string{};
            for (auto index = at; index < (left ? node.children.front().first : node.op); ++index) {
                op += text.tokens[index].text;
            }
            if (comparison_kind(op) != '\0') {
                diagnostics_.push_back({"comparison-fold", diagnostic_severity::error,
                    span_of(at, span),
                    "a fold over '" + op + "' compares the bool result of one comparison with "
                    "the next element, which is unsafe - fold a test of each element, as "
                    "'(... && (xs " + op + " n))'"});
            }
        }
        if (node.kind == expression_kind::assignment && node.children.size() == 2 &&
            text.tokens[node.op].text == "=") {
            check_literal_assignment(text, node, span, point);
        }
        if (node.kind == expression_kind::call && text.tokens[node.op].text == "(") {
            check_literal_arguments(text, node, span, point);
            check_literal_cast(text, node, span, point);
        }
        if (node.kind == expression_kind::assignment && node.children.size() == 2) {
            check_zero_divisor(text, text.tokens[node.op].text, node.children[0],
                               node.children[1], span, point);
        }
        if (node.kind == expression_kind::is_as && text.tokens[node.op].text == "as") {
            check_distinct_conversion(text, node, span, point);
            check_type_operand_of_as(text, node.children[0], span, point);
            check_bare_type_marker(text, node.children[1], "as", span, point);
        }
        if (node.kind == expression_kind::is_as && text.tokens[node.op].text == "is") {
            check_type_subject(text, node.children[0], node.children[1], span, point);
        }
        if (node.kind == expression_kind::inspect) {
            for (auto index = std::size_t{2}; index < node.children.size(); ++index) {
                check_type_subject_alternative(text, node.children[0], node.children[index],
                                               span, point);
            }
        }
        if (node.kind == expression_kind::pattern_test) {
            check_type_subject_alternative(text, node.children[0], node.children[1], span, point);
        }
        if (node.kind == expression_kind::name && !member) {
            check_object_template_arguments(text, node, span, point);
        }
        if (node.kind == expression_kind::literal) {
            for (auto index = node.first; index < node.last; ++index) {
                if (text.tokens[index].kind != expression_token_kind::string) continue;
                // A nested literal is located only where it is reported.
                const auto at = path_.empty() ? span_of(index, span) : span;
                const auto nested = interpolated_expressions(text.tokens[index].text);
                for (auto ordinal = std::size_t{0}; ordinal < nested.size(); ++ordinal) {
                    const auto interpolated = parse_expression_text(nested[ordinal]);
                    path_.insert(path_.end(), {index, ordinal});
                    check(interpolated, interpolated.root, at, point);
                    path_.resize(path_.size() - 2);
                }
            }
        }
        for (auto index = std::size_t{0}; index < node.children.size(); ++index) {
            check(text, node.children[index], span, point,
                  node.kind == expression_kind::member && index == 1);
        }
    }

    // The `@newtype`, `@quantity` or `@unit` type that a deduced local
    // initialized with `x as T` or `T(...)` has, or null.
    auto deduced_distinct_type(const scope_entry& local) const -> const scope_entry* {
        const auto* declaring = local.declaring_statement;
        const auto* form = declaring == nullptr
            ? nullptr : std::get_if<statement::declaration_form>(&declaring->form);
        if (form == nullptr || !form->declaration) return nullptr;
        const auto& text = form->declaration->initializer.tree();
        const auto* value = whole_expression(text);
        if (value == nullptr) return nullptr;
        if (value->kind == expression_kind::is_as && value->children.size() == 2 &&
            text.tokens[value->op].text == "as") {
            return distinct_type(text, value->children[1], scopes_.at(*declaring), false);
        }
        return value->kind == expression_kind::call
            ? distinct_type(text, value->children.front(), scopes_.at(*declaring), false)
            : nullptr;
    }

    // The `@newtype`, `@quantity` or `@unit` type that a name, `x` or
    // `lib::x`, declared at `point` has, or that it names, also through an
    // alias, or null. A template's arguments, as `<int>` in `Tagged<int>`,
    // are written to `arguments` without spaces.
    auto distinct_type(const expression_text& text, const expression& node, scope_point point,
                       bool declared_type, std::string* arguments = nullptr) const
        -> const scope_entry* {
        if (!point.valid()) return nullptr;
        if (declared_type && !is_name(text, node)) return distinct_value_type(text, node, point);
        // A capture `a$` has the type of what it copies.
        if (const auto* capture = declared_type && node.last == node.first + 1
                ? types_.name_at(text, node.first, point) : nullptr;
            capture != nullptr && capture->declared_capture != nullptr) {
            const auto type = types_.type_of(*capture);
            const auto* found = type ? types_.declared_type(*type) : nullptr;
            if (const auto* aliased = found != nullptr ? scopes_.aliased(*found) : nullptr) {
                found = aliased;
            }
            return found != nullptr && distinct_types_.contains(found->symbol) ? found : nullptr;
        }
        const auto unspaced = [](std::string_view value) {
            auto result = std::string{};
            for (const auto character : value) if (character != ' ') result += character;
            return result;
        };
        auto name = std::string{};
        for (auto index = node.first; index < node.last; ++index) {
            const auto& token = text.tokens[index];
            if (token.text == "<" && !name.empty() && text.tokens[node.last - 1].text == ">") {
                for (; arguments != nullptr && index < node.last; ++index) {
                    *arguments += unspaced(text.tokens[index].text);
                }
                break;
            }
            if (token.kind != expression_token_kind::identifier && token.text != "::") {
                return nullptr;
            }
            name += token.text;
        }
        using kind = scope_model::entry_kind;
        const auto* found = scopes_.lookup(name, point);
        if (found != nullptr) found = scopes_.resolve(*found);
        if (found != nullptr && declared_type) {
            if (found->kind != kind::object && found->kind != kind::parameter &&
                found->kind != kind::statement_parameter) {
                return nullptr;
            }
            if (found->type.is_wildcard()) return deduced_distinct_type(*found);
            auto type = std::string_view{found->type.text};
            if (const auto open = type.find('<'); open != type.npos && type.ends_with('>')) {
                if (arguments != nullptr) *arguments = unspaced(type.substr(open));
                type = type.substr(0, open);
            }
            found = scopes_.lookup(type, found->point());
            if (found != nullptr) found = scopes_.resolve(*found);
        }
        // A `@unit` type is itself an alias, of a type not declared here.
        if (const auto* aliased = found != nullptr ? scopes_.aliased(*found) : nullptr) {
            found = aliased;
        }
        return found != nullptr && found->kind == kind::type && distinct_types_.contains(found->symbol)
            ? found : nullptr;
    }

    static auto is_name(const expression_text& text, const expression& node) -> bool {
        return std::all_of(text.tokens.begin() + static_cast<std::ptrdiff_t>(node.first),
                           text.tokens.begin() + static_cast<std::ptrdiff_t>(node.last),
                           [](const expression_token& token) {
            return token.kind == expression_token_kind::identifier || token.text == "::";
        });
    }

    // The distinct type of a value that is not a name: `(a)` or an element
    // `v[i]` of a standard sequence of known type.
    auto distinct_value_type(const expression_text& text, const expression& node,
                             scope_point point) const -> const scope_entry* {
        const auto* value = &node;
        while (value->kind == expression_kind::group && value->children.size() == 1) {
            value = &value->children.front();
        }
        if (value != &node) return distinct_type(text, *value, point, true);
        if (value->kind != expression_kind::subscript || value->children.size() != 2) {
            return nullptr;
        }
        const auto sequence = types_.type_of(text, value->children.front(), point);
        if (!sequence || pointer_depth(sequence->type) != 0) return nullptr;
        const auto& core = sequence->type.core();
        static constexpr auto sequences =
            std::array<std::string_view, 4>{"vector", "array", "deque", "span"};
        if (core.kind != type_kind::name || core.components.size() != 2 ||
            core.components.front().identifier != "std" ||
            std::ranges::find(sequences, core.components.back().identifier) == sequences.end() ||
            core.components.back().arguments.empty()) {
            return nullptr;
        }
        const auto* found = types_.declared_type(
            known_type{core.components.back().arguments.front(), sequence->point});
        if (const auto* aliased = found != nullptr ? scopes_.aliased(*found) : nullptr) {
            found = aliased;
        }
        return found != nullptr && distinct_types_.contains(found->symbol) ? found : nullptr;
    }

    // The spelling of the name `node`, with a space after a `type` marker.
    static auto spelled_name(const expression_text& text, const expression& node) -> std::string {
        auto result = std::string{};
        for (auto index = node.first; index < node.last; ++index) {
            result += text.tokens[index].text;
            if (text.tokens[index].type_marker) result += ' ';
        }
        return result;
    }

    // `T is 0`: a value after `is` whose subject is visibly a type.
    auto check_type_subject(const expression_text& text, const expression& subject,
                            const expression& pattern, source_span span, scope_point point)
        -> void {
        if (!point.valid()) return;
        check_nullopt_test(text, subject, pattern, span, point);
        // `p is ("abc")` compares as `p == "abc"`.
        check_address_comparison(text, ungrouped(text.tokens, subject),
                                 ungrouped(text.tokens, pattern), span, point);
        if (pattern.kind == expression_kind::sequence) {
            check_bare_type_marker(text, pattern, "is", span, point);
            check_value_after_is(text, pattern, span, point);
            return;
        }
        // `x is (T)`: a parenthesized type is no value.
        if (pattern.kind == expression_kind::group && pattern.children.size() == 1 &&
            is_type_subject(text.tokens, pattern.children.front(), scopes_, point)) {
            const auto name = spelled_name(text, pattern.children.front());
            diagnostics_.push_back({"type-as-operand", diagnostic_severity::error,
                span_of(pattern.children.front().first, span),
                "'" + name + "' is a type, not a value - to test the type, write 'is " + name +
                "' without parentheses"});
            return;
        }
        if (!is_type_subject(text.tokens, subject, scopes_, point)) {
            // `u is (-1)` compares as `u == -1`.
            if (check_signedness_) check_signedness(text, subject, pattern, "is", span, point);
            return;
        }
        diagnostics_.push_back({"type-subject-value", diagnostic_severity::error,
            span_of(pattern.first, span),
            "'" + spelled_name(text, subject) + "' is a type, so it cannot be tested "
            "against a value - after 'is', write a type, a template or a concept"});
    }

    // `opt is std::nullopt_t` for a known `std::optional`, which holds a
    // value of its own type or none, never a `std::nullopt_t`.
    auto check_nullopt_test(const expression_text& text, const expression& subject,
                            const expression& pattern, source_span span, scope_point point)
        -> void {
        const auto name = spelled_name(text, pattern);
        if (name != "std::nullopt_t" && name != "::std::nullopt_t") return;
        const auto known = types_.type_of(text, subject, point);
        if (!known) return;
        const auto type = unaliased(known->type, scopes_, known->point);
        const auto& core = type.core();
        if (pointer_depth(type) != 0 || core.kind != type_kind::name ||
            core.components.size() != 2 || core.components.front().identifier != "std" ||
            core.components.back().identifier != "optional") {
            return;
        }
        diagnostics_.push_back({"nullopt-test", diagnostic_severity::error,
            span_of(pattern.first, span),
            "'is " + name + "' is never true for a std::optional; write 'is void' to test "
            "for no value"});
    }

    // `T as U`: a subject that is visibly a type has no value to convert.
    auto check_type_operand_of_as(const expression_text& text, const expression& subject,
                                  source_span span, scope_point point) -> void {
        if (!point.valid() || !is_type_subject(text.tokens, subject, scopes_, point)) return;
        diagnostics_.push_back({"type-subject-value", diagnostic_severity::error,
            span_of(subject.first, span),
            "'" + spelled_name(text, subject) + "' is a type, so it has no value to "
            "convert - 'as' converts a value"});
    }

    // `x is type`, `x as type`: the `type` marker without the dependent
    // type-id it marks, unless a declaration names a type `type`.
    auto check_bare_type_marker(const expression_text& text, const expression& operand,
                                std::string_view keyword, source_span span,
                                scope_point point) -> void {
        if (!point.valid() || operand.last != operand.first + 1 ||
            text.tokens[operand.first].text != "type" || scopes_.lookup("type", point) != nullptr ||
            !scopes_.lookup_cpp1("type", point).empty() || scopes_.in_unseen_base("type", point)) {
            return;
        }
        diagnostics_.push_back({"bare-type-marker", diagnostic_severity::error,
            span_of(operand.first, span),
            "'type' marks the dependent type-id after it, as in '" + std::string{keyword} +
            " type T::x', so it is no type alone - after '" + std::string{keyword} +
            "', write a type"});
    }

    // `a<b>(c)`: template arguments after a name that names an object, which
    // is no template, where Cpp1 reads `(a < b) > (c)`, unless a base not
    // declared here is searched first or the object holds a generic function
    // expression, whose `operator()` the arguments are for.
    auto check_object_template_arguments(const expression_text& text, const expression& name,
                                         source_span span, scope_point point) -> void {
        if (!point.valid()) return;
        auto spelling = std::string{};
        auto index = name.first;
        for (; index < name.last && text.tokens[index].text != "<"; ++index) {
            const auto& value = text.tokens[index];
            if (value.kind != expression_token_kind::identifier && value.text != "::") return;
            spelling += value.text;
        }
        if (index == name.last || index == name.first) return;
        const auto* found = scopes_.lookup(spelling, point);
        if (found != nullptr) found = scopes_.resolve(*found);
        using kind = scope_model::entry_kind;
        // A base of Cpp1 code may declare a template of the name.
        if (found == nullptr || found->is_template || scopes_.has_operator_call_template(*found) ||
            (spelling.find("::") == std::string::npos && scopes_.in_unseen_base(spelling, point)) ||
            (found->kind != kind::object && found->kind != kind::parameter &&
             found->kind != kind::statement_parameter)) {
            return;
        }
        diagnostics_.push_back({"object-template-arguments", diagnostic_severity::error,
            span_of(index, span),
            "'" + spelling + "' is a value, not a template, so it takes no template arguments - "
            "'<' after a name begins a template argument list when a '>' closes it"});
    }

    // `x is y`: a name after `is` is a type-id, so one that names an object,
    // a parameter, a value template parameter or a function declared here,
    // also on a Cpp1 line, does not compile.
    auto check_value_after_is(const expression_text& text, const expression& pattern,
                              source_span span, scope_point point) -> void {
        auto name = std::string{};
        for (auto index = pattern.first; index < pattern.last; ++index) {
            const auto& value = text.tokens[index];
            if (value.kind != expression_token_kind::identifier && value.text != "::") return;
            name += value.text;
        }
        const auto* found = scopes_.lookup(name, point);
        if (found != nullptr) found = scopes_.resolve(*found);
        using kind = scope_model::entry_kind;
        if (found == nullptr) {
            const auto cpp1 = scopes_.lookup_cpp1(name, point);
            if (!cpp1.empty() && std::ranges::all_of(cpp1, [](const auto* value) {
                    return value->kind == kind::object || value->kind == kind::function;
                })) {
                found = cpp1.front();
            }
        }
        if (found == nullptr || (found->kind != kind::object && found->kind != kind::parameter &&
                                 found->kind != kind::statement_parameter &&
                                 found->kind != kind::function &&
                                 (found->kind != kind::template_parameter ||
                                  found->type.empty()))) {
            return;
        }
        // `T: C` with `C` declared elsewhere may be a type that a concept constrains.
        if (found->kind == kind::template_parameter && found->type.kind == type_kind::name &&
            scopes_.lookup(found->type.text, point) == nullptr) {
            return;
        }
        diagnostics_.push_back({"value-after-is", diagnostic_severity::error,
            span_of(pattern.first, span),
            "'" + name + "' is a " + (found->kind == kind::function ? "function" : "value") +
            ", but a name after 'is' is a type - write 'is (" + name + ")' to test against it"});
    }

    // An alternative's patterns, as `check_type_subject`, and its bindings:
    // a type subject has no value to bind or take apart.
    auto check_type_subject_alternative(const expression_text& text, const expression& subject,
                                        const expression& alternative, source_span span,
                                        scope_point point) -> void {
        const auto parts = inspect_alternative_of(text.tokens, alternative);
        for (const auto* pattern : parts.patterns) {
            if (!parts.wildcard) check_type_subject(text, subject, *pattern, span, point);
        }
        const auto* bound = parts.destructuring != nullptr ? parts.destructuring : parts.binding;
        if (bound == nullptr || !point.valid() ||
            !is_type_subject(text.tokens, subject, scopes_, point)) {
            return;
        }
        diagnostics_.push_back({"type-subject-value", diagnostic_severity::error,
            span_of(bound->first, span),
            "'" + spelled_name(text, subject) + "' is a type, so it has no value to " +
            (bound == parts.binding ? "bind" : "take apart") + " - remove the " +
            (bound == parts.binding ? "'as' binding" : "destructuring")});
    }

    // `x / 0`, `x % 0`, `x /= 0` and `x %= 0` for an `x` of a known integer
    // type, which the division's check would report: a divisor that is an
    // integer literal 0, possibly parenthesized or negated.
    auto check_zero_divisor(const expression_text& text, std::string_view op,
                            const expression& numerator, const expression& divisor,
                            source_span span, scope_point point) -> void {
        if (op != "/" && op != "%" && op != "/=" && op != "%=") return;
        const auto& written = ungrouped(text.tokens, divisor);
        const auto& literal = written.kind == expression_kind::prefix &&
                text.tokens[written.op].text == "-" && written.children.size() == 1
            ? ungrouped(text.tokens, written.children.front()) : written;
        if (literal.kind != expression_kind::literal || literal.last != literal.first + 1 ||
            text.tokens[literal.first].kind != expression_token_kind::number ||
            detail::integer_literal_value(text.tokens[literal.first].text) != 0) {
            return;
        }
        const auto type = types_.type_of(text, numerator, point);
        if (!type || !integer_type_of(unaliased(type->type, scopes_, type->point))) return;
        diagnostics_.push_back({"division-by-zero", diagnostic_severity::error,
            span_of(divisor.first, span),
            "'" + spelled(text, numerator) + " " + std::string{op} + " " + spelled(text, divisor) +
            "' divides an integer by zero, which is undefined behavior"});
    }

    // `x = 300` for a `u8 x` (`check_literal_conversion`).
    auto check_literal_assignment(const expression_text& text, const expression& node,
                                  source_span span, scope_point point) -> void {
        if (!number_literal(text, node.children[1])) return;
        const auto type = types_.type_of(text, node.children[0], point);
        if (!type) return;
        const auto target = spelled(text, node.children[0]);
        check_literal_conversion(text, node.children[1], type->type, type->point, target,
                                 "assigning it to " + target, "assign", span);
    }

    // `f(300)` or `(300).f()` for a call that binds only to a function of
    // this translation unit, whose parameter of the argument is a `u8`; a
    // `forward` parameter and a typed pack take the argument's own type,
    // deduced in Cpp1.
    auto check_literal_arguments(const expression_text& text, const expression& call,
                                 source_span span, scope_point point) -> void {
        // Argument 0 is the object of `x.f()`.
        const auto& callee = call.children.front();
        const auto member = callee.kind == expression_kind::member &&
            text.tokens[callee.op].text == "." && !callee.children.empty();
        const auto argument = [&](std::size_t index) -> const expression& {
            if (index == 0) return member ? callee.children.front() : callee;
            const auto& item = call.children[index];
            return item.kind == expression_kind::argument && !item.children.empty()
                ? item.children.front() : item;
        };
        auto any = false;
        for (auto index = std::size_t{member ? 0u : 1u}; index < call.children.size(); ++index) {
            any = any || number_literal(text, argument(index));
        }
        if (!any) return;
        const auto candidates = types_.callees(text, call, point);
        if (candidates.functions.size() != 1 || candidates.unseen_function ||
            candidates.cpp1_named) {
            return;
        }
        const auto& function = *candidates.functions.front();
        for (auto index = std::size_t{member ? 0u : 1u}; index < call.children.size(); ++index) {
            const auto* parameter = candidates.parameter_for(function, index);
            if (parameter == nullptr || parameter->passing == passing_style::forward ||
                parameter->is_variadic || !number_literal(text, argument(index))) {
                continue;
            }
            const auto target = "parameter " + parameter->name;
            check_literal_conversion(text, argument(index), parameter->type,
                                     scopes_.inside(function.symbol), target,
                                     "passing it to " + target, "pass", span);
        }
    }

    // `u8(300)`, `int(2.7)` or `(300).u8()`: a literal converted by a call of
    // a type with one argument, checked against that type.
    auto check_literal_cast(const expression_text& text, const expression& call,
                            source_span span, scope_point point) -> void {
        const auto& callee = call.children.front();
        const expression* type = nullptr;
        const expression* value = nullptr;
        if (callee.kind == expression_kind::name && call.children.size() == 2) {
            type = &callee;
            const auto& item = call.children[1];
            value = item.kind == expression_kind::argument && !item.children.empty()
                ? &item.children.front() : &item;
        }
        else if (callee.kind == expression_kind::member && text.tokens[callee.op].text == "." &&
                 callee.children.size() == 2 && call.children.size() == 1) {
            type = &callee.children[1];
            value = &callee.children.front();
        }
        if (type == nullptr || !number_literal(text, *value)) return;
        check_literal_conversion(text, *value, parse_type(text.tokens, type->first, type->last),
                                 point, "", "converting it", "convert", span);
    }

    // Whether `node` is a number literal, possibly parenthesized or negated.
    static auto number_literal(const expression_text& text, const expression& node) -> bool {
        const auto& written = ungrouped(text.tokens, node);
        const auto& literal = written.kind == expression_kind::prefix &&
                text.tokens[written.op].text == "-" && written.children.size() == 1
            ? ungrouped(text.tokens, written.children.front()) : written;
        return literal.kind == expression_kind::literal && literal.last == literal.first + 1 &&
            text.tokens[literal.first].kind == expression_token_kind::number;
    }

    // `value`, converted to `target` of the type `type` written at
    // `type_point` (to the type alone when `target` is empty, as by a
    // call of the type), as `doing` says and `verb` suggests: an integer literal,
    // possibly parenthesized or negated, whose value the target's integer
    // type cannot hold, which Cpp1's conversion would change, or a
    // floating-point literal, which initializing an integer from narrows, or
    // whose magnitude a floating-point target rounds to infinity; a
    // negative one for an unsigned type whose width depends on the platform,
    // as `std::size_t`, too. `bool` counts as an unsigned 1-bit type.
    auto check_literal_conversion(const expression_text& text, const expression& value,
                                  const type_id& type, scope_point type_point,
                                  const std::string& target, const std::string& doing,
                                  std::string_view verb, source_span span) -> void {
        if (!number_literal(text, value)) return;
        const auto& written = ungrouped(text.tokens, value);
        const auto negated = written.kind == expression_kind::prefix;
        const auto& literal = negated ? ungrouped(text.tokens, written.children.front()) : written;
        const auto& token = text.tokens[literal.first].text;
        const auto number = detail::integer_literal_value(token);
        const auto floating =
            detail::is_floating_literal(token) && !detail::has_user_defined_suffix(token);
        if (!number && !floating) return;
        const auto core = unaliased(type, scopes_, type_point);
        // The target and its type, or for a conversion, which has no target, the type.
        const auto of_type = [&](const std::string& spelling) {
            return target.empty() ? "type " + spelling : target + ", of type " + spelling;
        };
        if (const auto range = floating ? floating_range_of(core) : std::nullopt;
            range && floating_literal_magnitude(token) >= range->overflow) {
            diagnostics_.push_back({"narrowing-assignment", diagnostic_severity::error,
                span_of(value.first, value.last, span),
                "'" + spelled(text, written) + "' does not fit in " + of_type(type.text) +
                " (greatest " + range->greatest + "), which would make it infinite"});
            return;
        }
        // `char` is signed or unsigned by the platform, so it holds a value
        // that one of `i8` and `u8` holds; `bool` holds 0 and 1.
        const auto is_char = is_fundamental(core, "char");
        const auto integer = is_char ? std::optional{integer_type{true, 8}}
            : is_fundamental(core, "bool") ? std::optional{integer_type{false, 1}}
            : integer_type_of(core);
        if (!integer) return;
        const auto& spelled_type = type.text;
        const auto spelled_value = spelled(text, written);
        const auto suggestion = " - write 'unchecked_narrow<" + spelled_type + ">(" +
            spelled_value + ")' to " + std::string{verb} + " the truncated value";
        if (floating || (integer->bits == 0 && negated && !integer->is_signed && *number != 0)) {
            diagnostics_.push_back({"narrowing-assignment", diagnostic_severity::error,
                span_of(value.first, value.last, span),
                "'" + spelled_value + (floating ? "' is floating-point, so " : "' is negative, so ") +
                doing + (target.empty() ? " to " : ", of ") + (floating ? "integer" : "unsigned") +
                " type " + spelled_type + (target.empty() ? "" : ",") + " narrows" + suggestion});
            return;
        }
        if (integer->bits == 0) return;
        // The magnitudes of the least and greatest values of the target type.
        const auto bits = integer->bits - (integer->is_signed ? 1 : 0);
        const auto greatest = bits == 64 ? UINT64_MAX : (std::uint64_t{1} << bits) - 1;
        const auto least = integer->is_signed ? greatest + 1 : 0;
        if (negated ? *number <= least : *number <= (is_char ? 255 : greatest)) return;
        diagnostics_.push_back({"narrowing-assignment", diagnostic_severity::error,
            span_of(value.first, value.last, span),
            "'" + spelled_value + "' does not fit in " + of_type(spelled_type) + " (" + (integer->is_signed ? "-" : "") + std::to_string(least) + " to " +
            std::to_string(greatest) + (is_char ? " or 0 to 255" : "") + ")" + suggestion});
    }

    // Whether the underlying type of the distinct type `type` is `other`.
    auto has_underlying(const scope_entry& type, const scope_entry& other) const -> bool {
        const auto* found = scopes_.lookup(distinct_types_.at(type.symbol),
                                           type.point());
        if (found != nullptr) found = scopes_.resolve(*found);
        if (const auto* aliased = found != nullptr ? scopes_.aliased(*found) : nullptr) {
            found = aliased;
        }
        return found != nullptr && found->symbol == other.symbol;
    }

    // `x as T` between two distinct value types: neither converts to the
    // other, unless one is the other's underlying type.
    auto check_distinct_conversion(const expression_text& text, const expression& node,
                                   source_span span, scope_point point) -> void {
        auto source_arguments = std::string{};
        auto target_arguments = std::string{};
        const auto* source = distinct_type(text, node.children[0], point, true, &source_arguments);
        const auto* target = distinct_type(text, node.children[1], point, false,
                                           &target_arguments);
        // Two specializations of one template are distinct types too.
        const auto specializations = source != nullptr && target != nullptr &&
            source->symbol == target->symbol && !source_arguments.empty() &&
            !target_arguments.empty() && source_arguments != target_arguments;
        if (source == nullptr || target == nullptr ||
            (source->symbol == target->symbol && !specializations) ||
            has_underlying(*source, *target) || has_underlying(*target, *source)) {
            return;
        }
        diagnostics_.push_back({"newtype-conversion", diagnostic_severity::error, span,
            "no conversion between distinct types " + source->name + source_arguments + " and " +
            target->name + target_arguments + " - convert through the underlying type" +
            (specializations ? std::string{}
                : ", as in '(" + spelled(text, node.children[0]) + " as " +
                    distinct_types_.find(source->symbol)->second + ") as " +
                    spelled(text, node.children[1]) + "'")});
    }

    static auto spelled(const expression_text& text, const expression& node) -> std::string {
        auto result = std::string{};
        const auto word = [](char value) {
            return std::isalnum(static_cast<unsigned char>(value)) != 0 || value == '_';
        };
        for (auto index = node.first; index < node.last; ++index) {
            // A capture or function expression as written, `x$` for `_0`.
            const auto* rewritten = text.rewritten_at(index);
            const auto& token = rewritten != nullptr ? rewritten->written : text.tokens[index].text;
            // Adjacent string literals, `"a" "b"`, are spelled apart, and so
            // is a word after an operand, `(x) as T` or `x$ as T`.
            if (!result.empty() && !token.empty() &&
                ((word(token.front()) &&
                  (word(result.back()) ||
                   std::string_view{")]$\"'"}.find(result.back()) != std::string_view::npos)) ||
                 (index > node.first &&
                  text.tokens[index - 1].kind == expression_token_kind::string &&
                  text.tokens[index].kind == expression_token_kind::string))) {
                result += ' ';
            }
            result += token;
        }
        return result;
    }

    // Whether `node` is a string literal without an interpolation, an array.
    static auto is_array_literal(const expression_text& text, const expression& node) -> bool {
        if (node.kind != expression_kind::literal || node.first == node.last) return false;
        for (auto index = node.first; index < node.last; ++index) {
            const auto& token = text.tokens[index];
            if (token.kind != expression_token_kind::string ||
                !interpolated_expressions(token.text).empty()) {
                return false;
            }
        }
        return true;
    }

    // A pointer, a string literal included, compared with a string literal
    // compares addresses.
    auto check_address_comparison(const expression_text& text, const expression& left,
                                  const expression& right, source_span span,
                                  scope_point point) -> void {
        const auto left_literal = is_array_literal(text, left) && !is_array_literal(text, right);
        if (!left_literal && !is_array_literal(text, right)) return;
        const auto& value = left_literal ? right : left;
        const auto type = types_.type_of(text, value, point);
        if (!type) return;
        const auto unaliased_type = unaliased(type->type, scopes_, type->point);
        const auto* pointer = &unaliased_type;
        while (pointer->kind == type_kind::constant && !pointer->children.empty()) {
            pointer = &pointer->children.front();
        }
        if (pointer->kind != type_kind::pointer) return;
        const auto& literal = left_literal ? left : right;
        // The view of the literal's character type.
        const auto& first = text.tokens[literal.first].text;
        const auto prefix =
            std::string_view{first}.substr(0, detail::encoding_prefix_size(first, 0));
        const auto* view = prefix == "u8" ? "std::u8string_view"
            : prefix == "u" ? "std::u16string_view" : prefix == "U" ? "std::u32string_view"
            : prefix == "L" ? "std::wstring_view" : "std::string_view";
        diagnostics_.push_back({"pointer-string-comparison", diagnostic_severity::error,
            span_of(value.first, span),
            "comparing the pointer '" + spelled(text, value) + "' with a string literal "
            "compares addresses - write '" + view + "(" + spelled(text, value) + ")' to "
            "compare the text with " + spelled(text, literal)});
    }

    auto check_signedness(const expression_text& text, const expression& left,
                          const expression& right, const std::string& op, source_span span,
                          scope_point point) -> void {
        const auto equality = op == "==" || op == "!=" || op == "is";
        const auto lhs = signedness(text, left, point, equality);
        const auto rhs = signedness(text, right, point, equality);
        if (!lhs || !rhs || *lhs == *rhs) return;
        const auto* opt_out = op == "<" ? "unchecked_cmp_less to opt out"
            : op == "<=" ? "unchecked_cmp_less_eq to opt out"
            : op == ">" ? "unchecked_cmp_greater to opt out"
            : op == ">=" ? "unchecked_cmp_greater_eq to opt out"
            : op == "!=" ? "std::cmp_not_equal to compare the values"
            : "std::cmp_equal to compare the values";
        // A signed literal operand, as `0` in `s > 0`, is made unsigned with a `u` suffix.
        const auto& literal = ungrouped(text.tokens, *lhs ? left : right);
        const auto suffix = literal.kind == expression_kind::literal &&
                literal.last == literal.first + 1 &&
                text.tokens[literal.first].kind == expression_token_kind::number
            ? "write '" + text.tokens[literal.first].text + "u' for an unsigned literal, "
            : std::string{};
        diagnostics_.push_back({"mixed-sign-comparison", diagnostic_severity::error,
            span_of(left.first, span),
            "'" + spelled(text, left) + " " + op + " " + spelled(text, right) +
            "' is a mixed signed/unsigned comparison, which is unsafe - " + suffix +
            "use 'as' to change the signedness of one operand, or " + opt_out});
    }

    const known_types& types_;
    const scope_model& scopes_;
    bool check_signedness_;
    bool literals_either_sign_;
    const std::map<symbol_id, std::string>& distinct_types_;
    std::vector<diagnostic>& diagnostics_;
    // The text being checked, which locates its tokens, and the path from it
    // to the interpolation being checked, as a mention's path.
    const parsed_expression* located_ = nullptr;
    std::vector<std::size_t> path_;

    // Where token `token` of the text or interpolation being checked is.
    auto span_of(std::size_t token, source_span span) const -> source_span {
        if (located_ == nullptr) return span;
        if (path_.empty()) return token_span(*located_, token, span);
        auto path = path_;
        path.push_back(token);
        return interpolated_span(*located_, path).value_or(span);
    }

    // Where the tokens [first, last) of the text or interpolation being checked are.
    auto span_of(std::size_t first, std::size_t last, source_span span) const -> source_span {
        return {span_of(first, span).begin, span_of(last - 1, span).end};
    }
};

// The `@newtype`, `@quantity` and `@unit` types, which do not convert to each
// other, each with its underlying type.
auto distinct_types_of(const ir_program& program) -> std::map<symbol_id, std::string> {
    auto result = std::map<symbol_id, std::string>{};
    ir_detail::visit_declarations(program.declarations, [&](const ir_declaration& declaration) {
        if (declaration.kind != declaration_kind::type) return;
        for (const auto* metaclass : {"newtype", "quantity", "unit"}) {
            if (const auto* arguments = metaclass_arguments_of(declaration, metaclass)) {
                result.emplace(declaration.symbol,
                               arguments->empty() ? std::string{} : arguments->front());
            }
        }
    });
    return result;
}

}  // namespace

auto check_comparisons(const ir_program& program, const known_types& types,
                       bool check_signedness, const experiment_set& experiments,
                       std::vector<diagnostic>& diagnostics) -> void {
    const auto& scopes = types.scopes();
    const auto distinct_types = experiments.enabled("newtype")
        ? distinct_types_of(program) : std::map<symbol_id, std::string>{};
    auto checker = comparison_checker{types, check_signedness, experiments, distinct_types,
                                      diagnostics};
    // Everything lexically inside an `unsafe` block, function expressions too.
    const auto unsafe_blocks = experiments.enabled("unsafe")
        ? ir_detail::unsafe_spans(program.declarations) : std::vector<source_span>{};
    visit_texts(program, scopes, [&](const parsed_expression& text, source_span span,
                                     scope_point point) {
        checker.check(text, span, point, ir_detail::inside_any(unsafe_blocks, span));
    });
    // The values returned from a function with a declared result type, and
    // the default arguments of its parameters.
    ir_detail::visit_declarations(program.declarations, [&](const ir_declaration& declaration) {
        if (declaration.is_generated || declaration.kind != declaration_kind::function) return;
        const auto inside = scopes.inside(declaration.symbol);
        for (const auto& parameter : declaration.parameters) {
            checker.check_initializer(parameter.default_value, parameter.type, inside, false,
                                      "parameter " + parameter.name, parameter.name_span);
        }
        if (return_form_of(declaration) != return_form::declared) return;
        if (!declaration.function_statements) {
            checker.check_initializer(expression_body_text(declaration.body), declaration.type,
                                      inside, true, "the result", declaration.span);
            return;
        }
        ir_detail::visit_statements(declaration.function_statements->statements,
                                    [&](const statement& value) {
            const auto* returned = std::get_if<statement::expression_form>(&value.form);
            if (returned != nullptr && value.kind == statement_kind::return_statement) {
                checker.check_initializer(returned->text, declaration.type, inside, true,
                                          "the result", value.span);
            }
        });
    });
}

}  // namespace cppfront_nextgen::safety_detail
