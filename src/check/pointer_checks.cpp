// `check_pointer_safety`: cppfront's partial pointer-safety rules.

#include "safety_detail.hpp"

namespace cppfront_nextgen::safety_detail {

namespace {

auto is_star_run(std::string_view text) -> bool {
    return !text.empty() && text.find_first_not_of('*') == std::string_view::npos;
}

auto is_assignment_operator(std::string_view text) -> bool {
    return text == "=" || text == "+=" || text == "-=" || text == "*=" || text == "/=" ||
        text == "%=" || text == "<<=" || text == ">>=" || text == "&=" || text == "|=" ||
        text == "^=";
}

auto is_null_or_integer(const token& value) -> bool {
    return value.text == "nullptr" || value.kind == token_kind::integer_literal;
}

// cppfront's partial pointer-safety rules: a name is a pointer when it is
// declared with a `*` type, returns one, or is deduced from `x&`, `x*` or a
// pointer-valued name or call. Names are the program's resolved references.
class pointer_checker final {
public:
    pointer_checker(const ir_program& program, const scope_model& scopes,
                    const token_list& tokens)
        : program_{program}, scopes_{scopes}, all_tokens_{&tokens}, tokens_{&tokens} {
        for (auto index = std::size_t{0}; index < tokens.size(); ++index) {
            token_index_[key(tokens[index].span.begin)] = index;
        }
        ir_detail::visit_declarations(program.declarations, [&](const ir_declaration& value) {
            if (value.kind != declaration_kind::function || value.symbol == invalid_symbol ||
                !deduces_result_type(value)) {
                return;
            }
            const auto* returned = value.function_statements ? nullptr : &value.body;
            if (value.function_statements) {
                ir_detail::visit_statements(value.function_statements->statements,
                                            [&](const statement& item) {
                    const auto* form = std::get_if<statement::expression_form>(&item.form);
                    if (returned == nullptr && item.kind == statement_kind::return_statement &&
                        form != nullptr && !form->text.empty()) {
                        returned = &form->text;
                    }
                });
            }
            const auto position = returned != nullptr ? returned->position_of(0) : std::nullopt;
            const auto found = position ? token_index_.find(key(*position)) : token_index_.end();
            if (found != token_index_.end()) returned_.emplace(value.symbol, found->second);
        });
        for (const auto& reference : program.references) {
            references_.try_emplace(key(reference.span), reference.symbol);
        }
    }

    auto check() -> std::vector<diagnostic> {
        // A template parameter's default is checked with its declaration's.
        auto template_parameters = std::set<std::pair<std::uint32_t, std::uint32_t>>{};
        ir_detail::visit_declarations(program_.declarations, [&](const ir_declaration& value) {
            check_null_defaults(value.template_parameters);
            for (const auto& parameter : value.template_parameters) {
                template_parameters.insert(
                    {parameter.name_span.begin.line, parameter.name_span.begin.column});
            }
        });
        for (const auto& value : program_.symbols) {
            if (value.kind == declaration_kind::object && !value.name.empty() &&
                !template_parameters.contains({value.span.begin.line, value.span.begin.column})) {
                check_null_initializer(value);
            }
        }
        check_uses(*tokens_);
        for (const auto& expression : program_.function_expressions) {
            for (const auto& capture : expression.captures) {
                check_uses(parser_detail::source_tokens(capture.expression));
            }
        }
        return std::move(diagnostics_);
    }

private:
    // Checks the uses in `tokens`, and in the interpolations of its string literals.
    auto check_uses(const token_list& tokens) -> void {
        const auto* section = std::exchange(tokens_, &tokens);
        for (auto index = std::size_t{0}; index < tokens.size(); ++index) {
            check_use(index);
            check_typed_value(index);
            check_string_arithmetic(index);
            if (tokens_ == all_tokens_) check_written_pointer(index);
        }
        for (const auto& value : tokens) {
            if (value.kind != token_kind::string_literal) continue;
            for (const auto& part : parser_detail::interpolation_tokens(value)) check_uses(part);
        }
        tokens_ = section;
    }

    struct shape final {
        int stars = 0;
        // A deduced type: the initializer's leading name and how it is used.
        const symbol* source = nullptr;
        int dereferences = 0;
        int addresses = 0;
    };

    static auto key(const source_position& position) -> std::uint64_t {
        return (std::uint64_t{position.line} << 32) | position.column;
    }

    // A capture's first token begins where the name replacing the capture does.
    static auto key(const source_span& span) -> std::pair<std::uint64_t, std::uint64_t> {
        return {key(span.begin), key(span.end)};
    }

    auto text(std::size_t index) const -> std::string_view {
        return index < (*tokens_).size() ? std::string_view{(*tokens_)[index].text} : "";
    }

    // The name token `index` spells, without the `*` of `p*`.
    auto name_text(std::size_t index) const -> std::string_view {
        auto result = text(index);
        if ((*tokens_)[index].kind == token_kind::pointer_dereference) result.remove_suffix(1);
        return result;
    }

    // The number of tokens of a value of type std::nullptr_t, `std::nullptr_t()`
    // or `decltype(nullptr){}`, beginning at token `index`, or zero.
    auto null_object_length(std::size_t index) const -> std::size_t {
        auto at = index + (text(index) == "::" ? 1 : 0);
        if (text(at) == "std::nullptr_t") ++at;
        else if (text(at) == "decltype" && text(at + 1) == "(" && text(at + 2) == "nullptr" &&
                 text(at + 3) == ")") {
            at += 4;
        }
        else return 0;
        if ((text(at) == "(" && text(at + 1) == ")") || (text(at) == "{" && text(at + 1) == "}")) {
            return at + 2 - index;
        }
        return 0;
    }

    // Whether the value beginning at `index` is null or an integer: `nullptr`,
    // an integer literal or `()`, in any number of grouping parentheses.
    auto is_null_value(std::size_t index) const -> bool {
        auto depth = std::size_t{0};
        while (text(index + depth) == "(") ++depth;
        if (depth > 0 && text(index + depth) == ")") return true;
        if (index + depth >= (*tokens_).size()) return false;
        auto length = null_object_length(index + depth);
        if (length == 0) {
            if (!is_null_or_integer((*tokens_)[index + depth])) return false;
            length = 1;
        }
        for (auto close = std::size_t{0}; close < depth; ++close) {
            if (text(index + depth + length + close) != ")") return false;
        }
        return true;
    }

    auto name_token(const symbol& value) const -> std::optional<std::size_t> {
        const auto found = token_index_.find(key(value.span.begin));
        if (found == token_index_.end()) return std::nullopt;
        for (auto index = found->second; index < (*all_tokens_).size() && index < found->second + 4;
             ++index) {
            if ((*all_tokens_)[index].text == value.name) return index;
        }
        return std::nullopt;
    }

    // The object, parameter or function without overloads token `index` names.
    auto referenced(std::size_t index) const -> const symbol* {
        const auto found = references_.find(key((*tokens_)[index].span));
        if (found == references_.end()) return nullptr;
        const auto* value = find_symbol(program_, found->second);
        if (value == nullptr || (value->kind != declaration_kind::object &&
                                 value->kind != declaration_kind::function)) {
            return nullptr;
        }
        // A call of an overloaded function may take any of its overloads, and
        // a Cpp1 line that holds a namespace function's name may declare one.
        const auto outside = scopes_.outside(value->id);
        if (value->kind == declaration_kind::function &&
            (scopes_.declared(outside.scope, value->name).size() > 1 ||
             (scopes_.enclosing_type(outside) == nullptr &&
              program_.cpp1.holds(value->name)))) {
            return nullptr;
        }
        // An unqualified name may name a member of a base of Cpp1 code
        // instead, and a using-directive of Cpp1 code's names may add an overload.
        const auto qualified = index > 0 && (text(index - 1) == "::" || text(index - 1) == ".");
        const auto at = scopes_.at((*tokens_)[index].span.begin);
        if (!qualified && (scopes_.in_unseen_base(name_text(index), at) ||
                           (value->kind == declaration_kind::function &&
                            scopes_.nominates_unseen(name_text(index), at)))) {
            return nullptr;
        }
        return value;
    }

    // The data member or function `index` names in `object.member`, when
    // `object` is declared with a type declared here, possibly const,
    // qualified, an alias or a template's specialization, which has that
    // member and, for a function, no overload of it.
    auto member_referenced(std::size_t index) const -> const symbol* {
        const auto& object_token = (*tokens_)[index - 2];
        // A member of a captured `this$` is the one the resolver finds.
        if (is_capture_name(object_token.text)) {
            if (const auto* member = referenced(index)) return member;
        }
        const auto* object = referenced(index - 2);
        if (object == nullptr || object->kind != declaration_kind::object) return nullptr;
        const auto type = written_type(*object);
        const auto* core = &type;
        // A dereference `p*.m` names a member of the pointee.
        auto dereferences = object_token.kind == token_kind::pointer_dereference ? 1 : 0;
        while ((core->kind == type_kind::constant ||
                (dereferences != 0 && core->kind == type_kind::pointer)) &&
               !core->children.empty()) {
            if (core->kind == type_kind::pointer) --dereferences;
            core = &core->children.front();
        }
        if (dereferences != 0 || core->kind != type_kind::name || core->components.empty()) {
            return nullptr;
        }
        auto name = std::string{core->is_global ? "::" : ""};
        for (auto part = std::size_t{0}; part < core->components.size(); ++part) {
            if (part != 0) name += "::";
            name += core->components[part].identifier;
        }
        const auto* owner = scopes_.lookup(name, scopes_.at(object->span.begin));
        if (owner != nullptr) owner = scopes_.resolve(*owner);
        if (owner == nullptr || owner->kind != scope_model::entry_kind::type) return nullptr;
        if (scopes_.cpp1_specialized(*owner, *core, program_.cpp1)) return nullptr;
        const auto* member = scopes_.member(*owner, name_text(index));
        using kind = scope_model::entry_kind;
        if (member == nullptr || (member->kind != kind::object &&
                                  (member->kind != kind::function ||
                                   scopes_.overloads(*member).size() != 1))) {
            return nullptr;
        }
        return find_symbol(program_, member->symbol);
    }

    // Whether `name` is a capture's `_N`, which replaces it in a function expression.
    static auto is_capture_name(std::string_view name) -> bool {
        return name.size() >= 2 && name.front() == '_' &&
            name.find_first_not_of("0123456789", 1) == std::string_view::npos;
    }

    auto all_text(std::size_t index) const -> std::string_view {
        return index < (*all_tokens_).size() ? std::string_view{(*all_tokens_)[index].text} : "";
    }

    // How many parentheses open at `start` and close at `end` in order, 2 in
    // `((v))`: the one at `start + i` closes at `end - i` when the depth after
    // each token from the first one that is not `(` stays above `i` before there.
    auto grouping_depth(std::size_t start, std::size_t end) const -> std::size_t {
        auto leading = std::size_t{1};
        while (start + leading < end && all_text(start + leading) == "(") ++leading;
        auto lowest = std::vector<std::size_t>{};
        auto depth = leading;
        for (auto index = start + leading; index < end; ++index) {
            if (all_text(index) == "(") ++depth;
            if (all_text(index) == ")") --depth;
            lowest.push_back(lowest.empty() ? depth : std::min(lowest.back(), depth));
        }
        auto result = std::size_t{1};
        while (result < leading && (end - result <= start + leading ||
                                    lowest[end - result - 1 - (start + leading)] > result)) {
            ++result;
        }
        return result;
    }

    // The first token of the value that deduces the type of `value`: the
    // initializer of an object of deduced type, `x := v` or `x: const _ = v`,
    // or the first returned value of a function whose result type is deduced.
    auto deduced_initializer(const symbol& value) const -> std::optional<std::size_t> {
        if (value.kind == declaration_kind::function) {
            const auto found = returned_.find(value.id);
            return found == returned_.end() ? std::nullopt : std::optional{found->second};
        }
        const auto name = name_token(value);
        if (!name) return std::nullopt;
        auto index = *name + 1;
        if (all_text(index) == ":=") return index + 1;
        if (all_text(index) != ":") return std::nullopt;
        for (auto depth = 0; all_text(index) != "=" || depth != 0; ++index) {
            const auto token = all_text(index);
            if (token == "(" || token == "[" || token == "<") ++depth;
            else if (token == ")" || token == "]" || token == ">") --depth;
            else if (token == ">>") depth -= 2;
            if (depth < 0 || token.empty() ||
                (depth == 0 && (token == "," || token == ";" || token == "{"))) {
                return std::nullopt;
            }
        }
        return index + 1;
    }

    // The tokens [first, last) of the section, spelled as a type.
    auto spelled_type(std::size_t first, std::size_t last) const -> type_id {
        auto spelled = std::string{};
        for (auto index = first; index < last; ++index) {
            spelled += all_text(index);
            spelled += ' ';
        }
        return parse_type(spelled);
    }

    // The end of the operand or type beginning at `index`: the first token
    // outside brackets and template argument lists that `part` does not hold.
    template <class Part>
    auto operand_end(std::size_t index, const Part& part) const -> std::size_t {
        const auto& tokens = *all_tokens_;
        while (index < tokens.size()) {
            const auto token = all_text(index);
            if (token == "(" || token == "[") {
                index = detail::bracket_end(tokens, index, tokens.size()) + 1;
            }
            else if (token == "<" && index > 0 && tokens[index - 1].kind == token_kind::identifier) {
                const auto close = detail::angle_close(tokens, index, tokens.size());
                if (!close) return index;
                index = *close + 1;
            }
            else if (part(tokens[index])) {
                ++index;
            }
            else {
                return index;
            }
        }
        return index;
    }

    // The type of the value beginning at token `start` of the section when
    // it is written there: `T` in the typed value `:T = v`, in
    // `unchecked_cast<T>(v)`, in `v as T` for a postfix expression `v`, and
    // in `inspect v -> T { ... }`.
    auto initializer_type(std::size_t start) const -> std::optional<type_id> {
        const auto& tokens = *all_tokens_;
        const auto ends = [&](std::size_t index) {
            const auto token = all_text(index);
            return index >= tokens.size() || token == ";" || token == "," || token == ")";
        };
        const auto type_part = [](const token& value) {
            return (value.kind == token_kind::identifier && value.text != "as" &&
                    value.text != "is") ||
                value.text == "::" || value.text == "->" || is_star_run(value.text);
        };
        // Grouping parentheses around the whole value, `((p as *int))`.
        if (all_text(start) == "(") {
            const auto end = detail::bracket_end(tokens, start, tokens.size());
            if (ends(end + 1)) return initializer_type(start + grouping_depth(start, end));
        }
        if (all_text(start) == ":") {
            auto depth = 0;
            for (auto index = start + 1; index < tokens.size(); ++index) {
                const auto token = all_text(index);
                if (depth == 0 && (token == "=" || token == "==")) {
                    return spelled_type(start + 1, index);
                }
                if (depth == 0 && (token == ";" || token == ")")) break;
                if (token == "(" || token == "[") ++depth;
                if (token == ")" || token == "]") --depth;
            }
            return std::nullopt;
        }
        if (all_text(start) == "unchecked_cast" && all_text(start + 1) == "<") {
            const auto close = detail::angle_close(tokens, start + 1, tokens.size());
            if (!close || all_text(*close) != ">" || all_text(*close + 1) != "(" ||
                !ends(detail::bracket_end(tokens, *close + 1, tokens.size()) + 1)) {
                return std::nullopt;
            }
            return spelled_type(start + 2, *close);
        }
        if (all_text(start) == "inspect") {
            const auto arrow = operand_end(start + 1, [](const token& value) {
                return value.text != "->" && value.text != "{" && value.text != ";";
            });
            const auto brace = operand_end(arrow + 1, type_part);
            if (all_text(arrow) != "->" || all_text(brace) != "{" ||
                !ends(detail::bracket_end(tokens, brace, tokens.size()) + 1)) {
                return std::nullopt;
            }
            return spelled_type(arrow + 1, brace);
        }
        const auto as = operand_end(start, [](const token& value) {
            return (value.kind == token_kind::identifier && value.text != "as" &&
                    value.text != "is") ||
                value.kind == token_kind::pointer_dereference || value.text == "this" ||
                value.text == "::" || value.text == "." || value.text == ".." ||
                value.text == "$" || value.text == "&" || is_star_run(value.text);
        });
        if (as == start || all_text(as) != "as") return std::nullopt;
        const auto end = operand_end(as + 1, type_part);
        if (end == as + 1 || !ends(end)) return std::nullopt;
        return spelled_type(as + 1, end);
    }

    // The pointer type that the string literal beginning at token `start` of
    // the section deduces, as `*const char` for `"abc"`: adjacent literals
    // without an interpolation or a suffix are an array, which decays to a
    // pointer to its first character.
    auto string_literal_type(std::size_t start, bool grouped = false) const
        -> std::optional<type_id> {
        const auto& tokens = *all_tokens_;
        // Grouping parentheses around the whole value, `("abc")`.
        if (all_text(start) == "(") {
            const auto close = detail::bracket_end(tokens, start, tokens.size());
            const auto after = all_text(close + 1);
            if (after != ";" && after != "," && after != ")") return std::nullopt;
            return string_literal_type(start + grouping_depth(start, close), true);
        }
        auto end = start;
        while (end < tokens.size() && tokens[end].kind == token_kind::string_literal) {
            const auto& literal = tokens[end].text;
            if (!detail::scan_interpolations(literal).parts.empty() ||
                (end + 1 < tokens.size() &&
                 parser_detail::is_literal_suffix(tokens[end], tokens[end + 1]))) {
                return std::nullopt;
            }
            ++end;
        }
        const auto after = all_text(end);
        if (end == start || (after != ")" && (grouped || (after != ";" && after != ",")))) {
            return std::nullopt;
        }
        return known_types::string_literal_type(tokens[start].text);
    }

    // The type of `value`: its declared type, or that of the value that
    // deduces it when that is written, `T` in `x := :T = v;`, or a string
    // literal's pointer.
    auto written_type(const symbol& value) const -> type_id {
        if (value.type.empty() || value.type.is_cpp1_auto() || is_deduced(value.type)) {
            const auto start = deduced_initializer(value);
            if (auto written = start ? initializer_type(*start) : std::nullopt) return *written;
            if (auto literal = start ? string_literal_type(*start) : std::nullopt) return *literal;
        }
        return value.type;
    }

    // `written_type(value)` through the type aliases declared here.
    auto value_type(const symbol& value) const -> type_id {
        return unaliased(written_type(value), scopes_, scopes_.at(value.span.begin));
    }

    // Whether `type` is deduced, possibly const: `_`, `const _` or `_ is C`.
    static auto is_deduced(const type_id& type) -> bool {
        const auto* core = &type;
        while (core->kind == type_kind::constant && !core->children.empty()) {
            core = &core->children.front();
        }
        return core->is_wildcard();
    }

    auto shape_of(const symbol& value) const -> shape {
        auto result = shape{};
        if (const auto type = value_type(value); !is_deduced(type)) {
            result.stars = pointer_depth(type);
            return result;
        }
        const auto start = deduced_initializer(value);
        if (!start) return result;
        auto index = *start;
        // Grouping parentheses around the whole initializer, `(p)`.
        auto groups = std::size_t{0};
        for (; text(index) == "("; ++index) ++groups;
        // A qualified name is its last name, `N::p`.
        if (text(index) == "::") ++index;
        while (index + 2 < (*tokens_).size() && text(index + 1) == "::" &&
               (*tokens_)[index].kind == token_kind::identifier) {
            index += 2;
        }
        if (index >= (*tokens_).size()) return result;
        // The initializer is a postfix expression on a name or `this`. Its
        // pointer depth follows the last name in it, `p`, `s.p` or `this.p`,
        // and the calls of a first name, dereferences and addresses after it;
        // one that ends in `&`, as `v[0]&`, is a pointer.
        const auto& first = (*tokens_)[index];
        const auto is_this = first.kind == token_kind::keyword && first.text == "this";
        if (first.kind != token_kind::pointer_dereference &&
            first.kind != token_kind::identifier && !is_this) {
            return result;
        }
        auto base = index;
        auto next = index + 1;
        if (text(next) == "$") ++next;
        if (first.kind == token_kind::pointer_dereference) result.dereferences = 1;
        auto called = false;
        auto unknown = false;
        auto address_last = false;
        for (;;) {
            const auto token = text(next);
            if (token != "." && token != "(" && token != "[" && token != "&" &&
                !is_star_run(token)) {
                break;
            }
            address_last = token == "&";
            if (token == "." && next + 1 < (*tokens_).size() &&
                ((*tokens_)[next + 1].kind == token_kind::identifier ||
                 (*tokens_)[next + 1].kind == token_kind::pointer_dereference)) {
                base = next + 1;
                next += 2;
                result.dereferences =
                    (*tokens_)[base].kind == token_kind::pointer_dereference ? 1 : 0;
                result.addresses = 0;
                called = unknown = false;
            }
            else if (token == "(" || token == "[") {
                // `fp*` of a pointer to a function is the function, called as `fp` is.
                if (token == "(" && base == index && !called && result.dereferences > 0 &&
                    result.addresses == 0 && postfix_star(next - 1)) {
                    const auto* named = referenced(index);
                    if (named != nullptr && call_pointer_depth(*named)) result.dereferences = 0;
                }
                const auto call_of_name = token == "(" && base == index && !is_this && !called &&
                    !unknown && result.dereferences == 0 && result.addresses == 0;
                called = called || call_of_name;
                unknown = unknown || !call_of_name;
                next = detail::bracket_end(*tokens_, next, (*tokens_).size()) + 1;
            }
            else if (is_star_run(token)) {
                result.dereferences += static_cast<int>(token.size());
                ++next;
            }
            else if (token == "&") {
                ++result.addresses;
                ++next;
            }
            else {
                break;
            }
        }
        for (; groups > 0; --groups, ++next) {
            if (text(next) != ")") return shape{};
        }
        if (next < (*tokens_).size() && text(next) != ";" && text(next) != ")" &&
            text(next) != ",") {
            return shape{};
        }
        const auto* source = unknown ? nullptr
            : base == index ? referenced(index)
            : text(base - 2) == "this" ? referenced(base) : member_referenced(base);
        if (source == nullptr) return address_last ? shape{.stars = 1} : shape{};
        if (called && source->kind != declaration_kind::function) {
            result.stars = std::max(
                0, call_pointer_depth(*source).value_or(0) + result.addresses -
                    result.dereferences);
            return result;
        }
        result.source = source;
        return result;
    }

    // The pointer depth of what calling `value` returns when it is a pointer
    // to a function: by its declared type, or by the function or function
    // pointer it is deduced from, `g` in `fp := g&`. A dereference of such a
    // pointer, `fp*`, is the function, called as the pointer is.
    auto call_pointer_depth(const symbol& value, int depth = 0) const -> std::optional<int> {
        const auto point = scopes_.at(value.span.begin);
        const auto unaliased_type = unaliased(value.type, scopes_, point);
        const auto& type = unaliased_type.core();
        if (type.is_function()) {
            return type.children.empty()
                ? 0 : pointer_depth(unaliased(type.children.back(), scopes_, point));
        }
        if (!is_deduced(value_type(value)) || depth > 16) return std::nullopt;
        const auto& from = cached_shape(value);
        if (from.source == nullptr) return std::nullopt;
        const auto net = from.addresses - from.dereferences;
        if (from.source->kind == declaration_kind::function) {
            if (net != 0 && net != 1) return std::nullopt;
            return std::max(0, pointer_level(from.source, 0, 0));
        }
        return net == 0 ? call_pointer_depth(*from.source, depth + 1) : std::nullopt;
    }

    auto cached_shape(const symbol& value) const -> const shape& {
        auto [found, inserted] = shapes_.try_emplace(&value);
        if (inserted) {
            // A declaration's tokens are the section's, not an interpolation's or a capture's.
            // While its shape is computed, an initializer that names the declaration itself,
            // `h := h(2)`, sees an empty shape.
            const auto* section = std::exchange(tokens_, all_tokens_);
            auto computed = shape_of(value);
            tokens_ = section;
            return shapes_[&value] = computed;
        }
        return found->second;
    }

    // The pointer depth of `value` with `dereferences` and `addresses` applied.
    auto pointer_level(const symbol* value, int dereferences, int addresses, int depth = 0)
        const -> int {
        if (value == nullptr || depth > 16) return addresses - dereferences;
        const auto& value_shape = cached_shape(*value);
        if (value_shape.source != nullptr) {
            return pointer_level(value_shape.source, dereferences + value_shape.dereferences,
                                 addresses + value_shape.addresses, depth + 1);
        }
        return value_shape.stars + addresses - dereferences;
    }

    auto is_pointer(const symbol* value, int dereferences, int addresses) const -> bool {
        return pointer_level(value, dereferences, addresses) > 0;
    }

    // Whether token `index` is a whole operand naming an object of class type,
    // whose `+` or `-` with a pointer is an operator call, as for `std::string`.
    auto is_class_object(std::size_t index) const -> bool {
        if (index < (*tokens_).size() && (*tokens_)[index].kind == token_kind::string_literal) {
            return is_interpolated_operand(index);
        }
        // A construction of a standard string, container or view, `std::string(q)`.
        if (text(index).starts_with("std::") &&
            (text(index + 1) == "(" || text(index + 1) == "{") &&
            (index == 0 || (text(index - 1) != "." && text(index - 1) != ".."))) {
            const auto type = parse_type(std::string{text(index)});
            const auto next =
                text(detail::bracket_end(*tokens_, index + 1, (*tokens_).size()) + 1);
            return (known_types::is_owning_standard(type) || known_types::is_standard_view(type)) &&
                next != "." && next != ".." && next != "(" && next != "[" && next != "$" &&
                next != "&" && !is_star_run(next);
        }
        if (index >= (*tokens_).size() || (*tokens_)[index].kind != token_kind::identifier) return false;
        if (index > 0 && (text(index - 1) == "." || text(index - 1) == ".." ||
                          text(index - 1) == "::")) {
            return false;
        }
        const auto next = text(index + 1);
        if (next == "." || next == ".." || next == "(" || next == "[" || next == "::" ||
            next == "$" || next == "&" || next == "<") {
            return false;
        }
        const auto* value = referenced(index);
        if (value == nullptr || value->kind != declaration_kind::object) return false;
        const auto type = value_type(*value);
        // A local deduced from an interpolated literal, a std::string.
        if (type.empty() || type.is_cpp1_auto() || is_deduced(type)) {
            const auto start = deduced_initializer(*value);
            if (!start) return false;
            const auto& tokens = *all_tokens_;
            auto end = *start;
            auto interpolates = false;
            for (; end < tokens.size() && tokens[end].kind == token_kind::string_literal; ++end) {
                interpolates = interpolates ||
                    !detail::scan_interpolations(tokens[end].text).parts.empty();
            }
            return interpolates && all_text(end) == ";";
        }
        return pointer_depth(type) == 0 && type.core().kind == type_kind::name &&
            !integer_signedness(type);
    }

    // Whether the adjacent string literals beginning at token `index` are a
    // whole operand with an interpolation, a std::string.
    auto is_interpolated_operand(std::size_t index) const -> bool {
        auto interpolates = false;
        for (; index < (*tokens_).size() &&
               (*tokens_)[index].kind == token_kind::string_literal; ++index) {
            const auto& literal = (*tokens_)[index].text;
            interpolates = interpolates || !detail::scan_interpolations(literal).parts.empty();
        }
        const auto next = text(index);
        return interpolates && next != "." && next != ".." && next != "(" && next != "[" &&
            next != "$" && next != "&" && !is_star_run(next);
    }

    // Whether `value` has a deduced type that is not visibly an integer: a
    // generic parameter, or a local not initialized with an integer,
    // character or `bool` literal.
    auto is_deduced_non_integer(const symbol& value) const -> bool {
        const auto type = value_type(value);
        if (!type.empty() && !type.is_cpp1_auto() && !is_deduced(type)) return false;
        const auto start = deduced_initializer(value);
        if (!start) return true;
        const auto& tokens = *all_tokens_;
        const auto index = *start;
        const auto& first = tokens[index];
        return index + 1 >= tokens.size() || tokens[index + 1].text != ";" ||
            !(first.kind == token_kind::integer_literal ||
              first.kind == token_kind::character_literal ||
              (first.kind == token_kind::keyword && (first.text == "true" || first.text == "false")));
    }

    auto add(std::size_t index, std::string code, std::string message) -> void {
        diagnostics_.push_back({std::move(code), diagnostic_severity::error,
                                (*tokens_)[index].span, std::move(message)});
    }

    auto check_null_initializer(const symbol& value) -> void {
        const auto name = name_token(value);
        if (!name || text(*name + 1) != ":" ||
            pointer_depth(unaliased(value.type, scopes_, scopes_.at(value.span.begin))) == 0) {
            return;
        }
        check_null_initializer(*name + 2);
    }

    // Each pointer value template parameter's default.
    auto check_null_defaults(const std::vector<template_parameter>& parameters) -> void {
        for (const auto& parameter : parameters) {
            if (parameter.default_value.empty() ||
                pointer_depth(unaliased(parameter.type, scopes_,
                                        scopes_.at(parameter.type.span.begin))) == 0) {
                continue;
            }
            if (const auto found = token_index_.find(key(parameter.type.span.begin));
                found != token_index_.end()) {
                check_null_initializer(found->second);
            }
        }
    }

    // The initializer after the type beginning at token `index`.
    auto check_null_initializer(std::size_t index) -> void {
        for (auto depth = 0; index < (*tokens_).size(); ++index) {
            if (text(index) == "(" || text(index) == "[" || text(index) == "{") ++depth;
            else if (text(index) == ")" || text(index) == "]" || text(index) == "}") {
                if (--depth < 0) return;
            }
            else if (depth == 0 && (text(index) == ";" || text(index) == ",")) return;
            else if (depth == 0 && (text(index) == "=" || text(index) == "==")) break;
        }
        ++index;
        if (index >= (*tokens_).size()) return;
        if (is_null_value(index)) {
            add(index, "pointer-null-initialization",
                "pointer cannot be initialized to null or int - leave it uninitialized and "
                "then set it to a non-null value when you have one");
        }
    }

    // A typed value of a pointer type, an unnamed object, `:*int = value`,
    // whose `:` is token `index`; a named declaration's `:` follows its name,
    // also a contextual word, `next: *int`.
    auto check_typed_value(std::size_t index) -> void {
        if (index == 0 || text(index) != ":") return;
        const auto previous = text(index - 1);
        const auto& name = (*tokens_)[index - 1];
        if (name.kind == token_kind::identifier ||
            (is_declaration_name(name) && !is_cpp1_reserved_name(name.text)) || previous == ")" ||
            previous == "]" || previous == ">" || previous == "...") {
            return;
        }
        auto spelled = std::string{};
        for (auto next = index + 1; next < (*tokens_).size() && text(next) != "=" &&
                                    text(next) != ";" && text(next) != "{";
             ++next) {
            spelled += text(next);
            spelled += ' ';
        }
        const auto point = scopes_.at((*tokens_)[index].span.begin);
        if (pointer_depth(unaliased(parse_type(spelled), scopes_, point)) == 0) return;
        check_null_initializer(index + 1);
    }

    // Whether the `*` that ends token `index` is postfix: it is binary when an
    // operand follows, and `p*()` calls `p*`.
    auto postfix_star(std::size_t index) const -> bool {
        const auto next = index + 1;
        if (text(next) == "(") return text(next + 1) == ")";
        if (next >= (*tokens_).size()) return true;
        const auto kind = (*tokens_)[next].kind;
        if (kind == token_kind::punctuation || kind == token_kind::pointer_suffix) {
            return text(next) != "::" && text(next) != "!" && text(next) != ":";
        }
        return kind == token_kind::end_of_file ||
            (detail::is_statement_word(text(next)) && !(*tokens_)[next].escaped_identifier);
    }

    // Whether the `(` at `index` groups rather than calls or begins a list.
    auto grouping(std::size_t index) const -> bool {
        if (index == 0) return true;
        const auto& previous = (*tokens_)[index - 1];
        if (previous.kind == token_kind::identifier) {
            return detail::is_statement_word(previous.text) && !previous.escaped_identifier;
        }
        return previous.text != ")" && previous.text != "]" && previous.text != ">" &&
            previous.text != "$" && previous.text != "...";
    }

    // Whether the operand beginning at token `start` is the right operand of a
    // binary `+` after an integer literal or a name that is neither a pointer,
    // of class type nor of a deduced type other than an integer literal's.
    auto adds_to(std::size_t start) -> bool {
        const auto left = start - 2;
        if (start < 2 || text(start - 1) != "+" ||
            !((*tokens_)[left].kind == token_kind::integer_literal ||
              ((*tokens_)[left].kind == token_kind::identifier && text(left - 1) != "." &&
               text(left - 1) != ".."))) {
            return false;
        }
        const auto* named = (*tokens_)[left].kind == token_kind::identifier
            ? referenced(left) : nullptr;
        return (named == nullptr || (!is_pointer(named, 0, 0) &&
                                     !is_deduced_non_integer(*named))) &&
            !is_class_object(left);
    }

    // Whether `op` is a binary operator that binds an operand after it before
    // a `+` or `-` that follows that operand does: `+`, `-`, `*`, `/` or `%`.
    static auto is_additive_or_multiplicative(std::string_view op) -> bool {
        return op == "+" || op == "-" || op == "*" || op == "/" || op == "%";
    }

    auto check_use(std::size_t index) -> void {
        const auto& value = (*tokens_)[index];
        const auto star = value.kind == token_kind::pointer_dereference;
        if (value.kind != token_kind::identifier && !star) return;
        // A member named through `this.` is checked like the bare name, and
        // one named through an object like the member of its type.
        const auto through_this =
            index > 1 && text(index - 1) == "." && text(index - 2) == "this";
        const auto through_object = index > 1 && text(index - 1) == "." && !through_this;
        if (index > 0 && !through_this && !through_object &&
            (text(index - 1) == "." || text(index - 1) == ".." || text(index - 1) == "->")) {
            return;
        }
        if (text(index + 1) == ":" || text(index + 1) == ":=") return;
        // `p*` is one token, whose `*` may still be binary, as in `p*(2)`.
        if (star && !postfix_star(index)) return;
        const auto* found = through_object ? member_referenced(index) : referenced(index);
        // The operand is the name, its postfix dereferences `pp**`, and any
        // grouping parentheses around them, `(p)`.
        auto start = through_this || through_object ? index - 2 : index;
        while (start > 1 && text(start - 1) == "::") start -= 2;
        auto last = index;
        auto dereferences = star ? 1 : 0;
        if (star || text(index + 1) != "(") {
            for (; is_star_run(text(last + 1)) && postfix_star(last + 1); ++last) {
                dereferences += static_cast<int>(text(last + 1).size());
            }
        }
        if (found != nullptr && dereferences > 0 && call_pointer_depth(*found)) dereferences = 0;
        if (found == nullptr || !is_pointer(found, dereferences, 0)) return;
        while (start > 0 && text(start - 1) == "(" && text(last + 1) == ")" &&
               grouping(start - 1)) {
            --start;
            ++last;
        }
        // The whole right operand of a binary `+`, after an integer literal or a
        // name that is neither a pointer, of class type nor of a deduced type
        // other than an integer literal's, as in `1 + p`.
        const auto next = text(last + 1);
        const auto whole = next != "." && next != ".." && next != "(" && next != "[" &&
            next != "->" && next != "*" && next != "&" && next != "$" && next != "::" &&
            next != "++" && next != "--";
        if (whole && adds_to(start)) {
            add(start - 1, "pointer-arithmetic",
                "+ - pointer arithmetic is illegal - use std::span or gsl::span instead");
        }
        auto op = last + 1;
        // In `s + p + t`, `s + p` is the left operand of the second `+`.
        const auto right_operand = start > 0 && is_additive_or_multiplicative(text(start - 1));
        const auto called = dereferences == 0 && text(op) == "(";
        if (called) op = detail::bracket_end(*tokens_, op, (*tokens_).size()) + 1;
        const auto operation = text(op);
        if (called && found->kind != declaration_kind::function &&
            call_pointer_depth(*found).value_or(0) == 0) {
            return;
        }
        if (operation == "++" || operation == "--" || operation == "[") {
            add(op, "pointer-arithmetic", std::string{operation} +
                " - pointer arithmetic is illegal - use std::span or gsl::span instead");
        }
        else if (operation == "~") {
            add(op, "pointer-bitwise", std::string{operation} +
                " - pointer bitwise manipulation is illegal - use std::bit_cast to convert to "
                "raw bytes first");
        }
        // `p += 1` is arithmetic, which the next branch names.
        else if (!called && is_assignment_operator(operation) && operation != "+=" &&
                 operation != "-=" && is_null_value(op + 1)) {
            add(op, "pointer-null-assignment", std::string{operation} +
                " - pointer assignment from null or integer is illegal");
        }
        else if ((operation == "+=" || operation == "-=" ||
                  ((operation == "+" || operation == "-") && !right_operand)) &&
                 !is_class_object(op + 1)) {
            add(op, "pointer-arithmetic", std::string{operation} +
                " - pointer arithmetic is illegal - use std::span or gsl::span instead");
        }
    }

    // Arithmetic on a value whose pointer type is written, as for a name
    // deduced from it: `(:*T = v)`, `(v as *T)` or `(inspect v -> *T { ... })`
    // in grouping parentheses at token `index`, `unchecked_cast<*T>(v)`, or
    // `v as *T` whose `as` is token `index`, followed by `+`, `-` or `[`.
    auto check_written_pointer(std::size_t index) -> void {
        auto type = std::optional<type_id>{};
        auto last = index;
        if (text(index) == "(" && grouping(index)) {
            type = initializer_type(index + 1);
            last = detail::bracket_end(*tokens_, index, (*tokens_).size());
        }
        else if (text(index) == "unchecked_cast" && text(index + 1) == "<") {
            const auto close = detail::angle_close(*tokens_, index + 1, (*tokens_).size());
            if (close && text(*close) == ">" && text(*close + 1) == "(") {
                type = spelled_type(index + 2, *close);
                last = detail::bracket_end(*tokens_, *close + 1, (*tokens_).size());
            }
        }
        else if (text(index) == "as") {
            last = operand_end(index + 1, [](const token& value) {
                return value.kind == token_kind::identifier || value.text == "::" ||
                    is_star_run(value.text);
            });
            if (last > index + 1) type = spelled_type(index + 1, last);
            --last;
        }
        if (!type ||
            pointer_depth(unaliased(*type, scopes_, scopes_.at((*tokens_)[index].span.begin))) == 0) {
            return;
        }
        const auto op = text(last + 1);
        const auto right_operand = index > 0 && text(index) != "as" &&
            is_additive_or_multiplicative(text(index - 1));
        if ((op == "[" || ((op == "+" || op == "-") && !right_operand)) &&
            !is_class_object(last + 2)) {
            add(last + 1, "pointer-arithmetic", std::string{op} +
                " - pointer arithmetic is illegal - use std::span or gsl::span instead");
        }
        else if (text(index) != "as" && op != "." && op != ".." && op != "*" && adds_to(index)) {
            add(index - 1, "pointer-arithmetic",
                "+ - pointer arithmetic is illegal - use std::span or gsl::span instead");
        }
    }

    // Whether token `index` is a whole operand that is visibly an integer, a
    // character or a bool: such a literal without a user-defined suffix, or a
    // name declared with such a type or deduced from such a literal.
    auto is_integral_operand(std::size_t index) const -> bool {
        if (index >= (*tokens_).size()) return false;
        const auto& value = (*tokens_)[index];
        const auto next = text(index + 1);
        if (next == "." || next == ".." || next == "(" || next == "[" || next == "::" ||
            next == "$" || next == "++" || next == "--" || next == "->" || next == "<" ||
            next == "as" || next == "is" ||
            (index > 0 && (text(index - 1) == "." || text(index - 1) == ".." ||
                           text(index - 1) == "::"))) {
            return false;
        }
        const auto plain_literal = [](const token& literal) {
            if (literal.kind == token_kind::character_literal) return literal.text.ends_with('\'');
            return literal.kind == token_kind::integer_literal &&
                literal.text.find_first_not_of("0123456789abcdefABCDEFxXuUlLzZ'") ==
                    std::string::npos;
        };
        if (plain_literal(value) || value.text == "true" || value.text == "false") return true;
        if (value.kind != token_kind::identifier) return false;
        const auto* found = referenced(index);
        if (found == nullptr || found->kind != declaration_kind::object) return false;
        const auto type = value_type(*found);
        if (!type.empty() && !type.is_cpp1_auto() && !is_deduced(type)) {
            if (integer_signedness(type)) return true;
            const auto* core = &type;
            while (core->kind == type_kind::constant && !core->children.empty()) {
                core = &core->children.front();
            }
            return core->text == "char" || core->text == "bool";
        }
        const auto start = deduced_initializer(*found);
        const auto& tokens = *all_tokens_;
        return start && *start + 1 < tokens.size() && plain_literal(tokens[*start]) &&
            tokens[*start + 1].text == ";";
    }

    // Whether token `index` is an ordinary or prefixed string literal without
    // an interpolation or a suffix, which is an array.
    auto is_array_literal(std::size_t index) const -> bool {
        if (index >= (*tokens_).size() || (*tokens_)[index].kind != token_kind::string_literal) {
            return false;
        }
        const auto& literal = (*tokens_)[index].text;
        return detail::scan_interpolations(literal).parts.empty() &&
            !(index + 1 < (*tokens_).size() &&
              parser_detail::is_literal_suffix((*tokens_)[index], (*tokens_)[index + 1]));
    }

    // `"abc" + 1`, `1 + "abc"` and `"abc" - 1`, whose whole operands are a
    // string literal, which decays to a pointer, and a visibly integral value.
    auto check_string_arithmetic(std::size_t index) -> void {
        const auto op = text(index);
        if (index == 0 || (op != "+" && op != "-")) return;
        const auto binds = [](std::string_view word) {
            return word == "+" || word == "-" || word == "*" || word == "/" || word == "%";
        };
        const auto message = std::string{op} +
            " - a string literal is an array, so this is pointer arithmetic, which is illegal - "
            "use std::string or std::string_view to concatenate or take a substring";
        // A run of adjacent string literals ends before the operator.
        if ((*tokens_)[index - 1].kind == token_kind::string_literal) {
            auto first = index - 1;
            while (first > 0 && (*tokens_)[first - 1].kind == token_kind::string_literal) --first;
            for (auto at = first; at < index; ++at) {
                if (!is_array_literal(at)) return;
            }
            if ((first == 0 || !binds(text(first - 1))) && is_integral_operand(index + 1) &&
                !binds(text(index + 2))) {
                add(index, "pointer-arithmetic", message);
            }
            return;
        }
        // Or begins after it.
        if (op != "+" || !is_integral_operand(index - 1) ||
            (index > 1 && binds(text(index - 2)))) {
            return;
        }
        auto last = index + 1;
        for (; last < (*tokens_).size() && (*tokens_)[last].kind == token_kind::string_literal;
             ++last) {
            if (!is_array_literal(last)) return;
        }
        const auto next = text(last);
        if (last == index + 1 || next == "[" || next == "." || next == ".." || binds(next)) return;
        add(index, "pointer-arithmetic", message);
    }

    const ir_program& program_;
    const scope_model& scopes_;
    const token_list* all_tokens_;
    mutable const token_list* tokens_;
    std::unordered_map<std::uint64_t, std::size_t> token_index_;
    std::map<std::pair<std::uint64_t, std::uint64_t>, symbol_id> references_;
    mutable std::unordered_map<const symbol*, shape> shapes_;
    // The first token of the first value each function of deduced result type returns.
    std::unordered_map<symbol_id, std::size_t> returned_;
    std::vector<diagnostic> diagnostics_;
};

}  // namespace

}  // namespace cppfront_nextgen::safety_detail

namespace cppfront_nextgen {

using namespace safety_detail;

auto check_pointer_safety(const ir_program& program, const scope_model& scopes,
                          const token_list& tokens) -> std::vector<diagnostic> {
    return pointer_checker{program, scopes, tokens}.check();
}

}  // namespace cppfront_nextgen
