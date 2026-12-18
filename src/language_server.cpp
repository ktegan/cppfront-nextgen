#include <cppfront_nextgen/language_server.hpp>
#include <cppfront_nextgen/translator.hpp>

#include <algorithm>
#include <cctype>
#include <exception>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

#include "cpp1_expression_renderer.hpp"
#include "declaration_bindings.hpp"
#include "ir_walk.hpp"
#include "known_types.hpp"
#include "member_calls.hpp"
#include "scope_model.hpp"

namespace cppfront_nextgen {

auto uri_path(std::string_view uri) -> std::string {
    constexpr auto scheme = std::string_view{"file://"};
    if (!uri.starts_with(scheme)) return {};
    uri.remove_prefix(scheme.size());
    // `file://host/path` names `/path`.
    uri.remove_prefix(std::min(uri.find('/'), uri.size()));
    const auto hex = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    auto result = std::string{};
    for (auto index = std::size_t{0}; index < uri.size(); ++index) {
        if (uri[index] == '%' && index + 2 < uri.size() && hex(uri[index + 1]) >= 0 &&
            hex(uri[index + 2]) >= 0) {
            result += static_cast<char>(hex(uri[index + 1]) * 16 + hex(uri[index + 2]));
            index += 2;
        }
        else {
            result += uri[index];
        }
    }
    return result;
}

namespace {

auto internal_error(std::string_view what) -> translation_result {
    auto result = translation_result{};
    result.diagnostics.push_back({"internal-error", diagnostic_severity::error, {},
                                  "internal error: " + std::string{what}});
    return result;
}

// The translation of `source`, or an `internal-error` diagnostic for an exception.
auto translate(const std::string& source, const translation_options& options)
    -> translation_result {
    try {
        return translator{}.translate_source(source, options);
    }
    catch (const std::exception& error) {
        return internal_error(error.what());
    }
    catch (...) {
        return internal_error("unknown exception");
    }
}

// Where the source declares `value`: for a generated symbol, the source
// declaration of the same name in the same scope that it replaces, such as an
// `@enum` enumerator or a `@union` alternative, else the nearest enclosing
// source declaration, such as the type a metafunction generated it in.
auto source_declaration(const ir_program& program, const symbol& value) -> const symbol& {
    if (!value.generated) return value;
    for (const auto& candidate : program.symbols) {
        if (!candidate.generated && candidate.parent == value.parent &&
            candidate.name == value.name) {
            return candidate;
        }
    }
    for (const auto* scope = find_symbol(program, value.parent); scope != nullptr;
         scope = find_symbol(program, scope->parent)) {
        if (!scope->generated) return *scope;
    }
    return value;
}

// The key of the file at `path`, the same for each spelling of its path.
auto canonical_path(const std::string& path) -> std::string {
    auto error = std::error_code{};
    const auto absolute = std::filesystem::absolute(path, error);
    auto canonical = std::filesystem::weakly_canonical(absolute, error);
    if (error) canonical = absolute;
    return canonical.lexically_normal().string();
}

// A `file:` URI of the absolute `path`, with the bytes other than letters,
// digits, `/` and `-._~` percent-encoded.
auto file_uri(std::string_view path) -> std::string {
    constexpr auto digits = std::string_view{"0123456789ABCDEF"};
    auto result = std::string{"file://"};
    for (const auto value : path) {
        const auto byte = static_cast<unsigned char>(value);
        if (std::isalnum(byte) != 0 || std::string_view{"/-._~"}.find(value) != std::string_view::npos) {
            result += value;
        }
        else {
            ((result += '%') += digits[byte >> 4]) += digits[byte & 15];
        }
    }
    return result;
}

// Where the source declares `value`, in this document or in an included header.
auto definition_of(const ir_program& program, const symbol& value) -> definition_response {
    const auto& declared = source_declaration(program, value);
    if (!declared.included) return {true, declared.span, {}, {}};
    return {true, declared.header_span, canonical_path(program.header_paths[declared.header]), {}};
}

using definitions = std::vector<std::pair<source_span, std::optional<definition_response>>>;

// The definitions of the names whose references the name table does not
// give: a name that an inspect alternative or a for-comprehension binds,
// which has no symbol, and a member `m` of `x.m`, or the function `f` that
// UFCS calls for `x.f()`, of an object whose type `known_types` finds: a type
// declared here, or the result of a function with named returns, whose
// members they are. A name that an alternative or comprehension binds
// defines itself.
auto further_definitions(const ir_program& program, const token_list& tokens,
                         const std::string& source, const translation_options& options)
    -> definitions {
    const auto text_of_source = source_text::from_bytes(source, options.experiments);
    const auto scopes = scope_model{program};
    const auto names = name_table{program, scopes, tokens, &text_of_source};
    const auto types = known_types{program, scopes, &names};
    // The functions with named returns, by where their result type is named.
    auto named_returns = std::map<std::pair<std::size_t, std::size_t>, const ir_declaration*>{};
    const auto add_named_returns = [&](const ir_declaration& value) {
        if (!value.named_returns.empty() && value.symbol != invalid_symbol) {
            const auto inside = scopes.inside(value.symbol);
            named_returns.emplace(std::pair{inside.scope, inside.ordinal}, &value);
        }
    };
    ir_detail::visit_declarations(program.declarations, add_named_returns);
    ir_detail::visit_declarations(program.included, add_named_returns);
    auto result = definitions{};
    const auto declared = [&](symbol_id id) -> std::optional<definition_response> {
        const auto* found = find_symbol(program, id);
        return found != nullptr ? std::optional{definition_of(program, *found)} : std::nullopt;
    };
    for (const auto& name : names.all()) {
        // `x.f()` whose fallback `f(x)` calls the function that the members
        // of an enclosing type hide.
        if (name.call.hidden != nullptr) {
            const auto* hidden = scopes.resolve(*name.call.hidden);
            if (const auto span = hidden != nullptr ? declared(hidden->symbol) : std::nullopt) {
                result.emplace_back(name.span, span);
            }
        }
        if (name.found != nullptr && name.found->is_expression_binding) {
            const auto& [line, column] = name.found->span.begin;
            const auto declares = line == name.span.begin.line && column == name.span.begin.column;
            result.emplace_back(name.span, declares ? std::nullopt
                                : std::optional{definition_response{true, name.found->span, {}, {}}});
        }
    }
    // A text, and the expression of each interpolation of its string literals.
    const auto visit_text = [&](const auto& visit, const expression_text& text) -> void {
        for (auto index = std::size_t{0}; index < text.tokens.size(); ++index) {
            if (text.tokens[index].kind != expression_token_kind::string) continue;
            for (const auto& nested : interpolated_texts(text, index)) visit(visit, nested);
        }
        const auto name_at = [&](std::size_t index) -> const name_resolution* {
            const auto position = text.position_of(index);
            return position ? names.at(*position) : nullptr;
        };
        const auto member = [&](const expression& node, bool called) {
            const auto index = node.children[1].first;
            const auto* name = name_at(index);
            if (name == nullptr || (name->target != nullptr && name->use != name_use::maybe_ufcs)) {
                return;
            }
            const auto point = scopes.at(name->span.begin);
            const auto object = types.type_of(text, node.children[0], point);
            if (!object) return;
            const auto& spelled = text.tokens[index].text;
            // `x.f()` calls the `f` that UFCS calls when `x` visibly has no member `f`.
            const auto ufcs = called && text.tokens[node.op].text == "." && name->target != nullptr;
            const auto defines = [&](const scope_model::entry* found) {
                const auto* target = found != nullptr ? scopes.resolve(*found) : nullptr;
                if (const auto span = target != nullptr ? declared(target->symbol) : std::nullopt) {
                    result.emplace_back(name->span, span);
                }
            };
            if (const auto* declared_type = types.declared_type(*object)) {
                const auto* type = scopes.aliased(*declared_type);
                if (type == nullptr) return;
                if (const auto* found = scopes.member(*type, spelled)) {
                    defines(found);
                }
                else if (called && text.tokens[node.op].text == "." && type->bases.empty()) {
                    // What lookup finds, else the function of the type's namespace
                    // that argument-dependent lookup finds.
                    defines(name->target != nullptr ? name->target
                                                    : namespace_function(*type, spelled, scopes, point));
                }
                return;
            }
            const auto returns = named_returns.find({object->point.scope, object->point.ordinal});
            if (returns != named_returns.end() && returns->second->type.text == object->type.text) {
                // A header's function names its returns in the header.
                const auto* function = find_symbol(program, returns->second->symbol);
                const auto path = function != nullptr && function->included
                    ? canonical_path(program.header_paths[function->header]) : std::string{};
                for (const auto& named : returns->second->named_returns) {
                    if (named.value.name == spelled) {
                        result.emplace_back(name->span,
                                            definition_response{true, named.value.name_span, path, {}});
                    }
                }
            }
            else if (ufcs && object->type.kind == type_kind::fundamental) {
                if (const auto span = declared(name->target->symbol)) {
                    result.emplace_back(name->span, span);
                }
            }
        };
        const auto walk = [&](const auto& self, const expression& node, bool called) -> void {
            switch (node.kind) {
            case expression_kind::member:
                self(self, node.children[0], false);
                if (node.children.size() == 2 && node.children[1].kind == expression_kind::name &&
                    node.children[1].last == node.children[1].first + 1) {
                    member(node, called);
                }
                return;
            case expression_kind::call:
                self(self, node.children[0], true);
                for (auto index = std::size_t{1}; index < node.children.size(); ++index) {
                    self(self, node.children[index], false);
                }
                return;
            default:
                break;
            }
            for (const auto& child : node.children) self(self, child, false);
        };
        walk(walk, text.root, false);
    };
    ir_detail::visit_source_texts(program, [&](const expression_text& text) {
        visit_text(visit_text, text);
    });
    return result;
}

}

auto language_server::open_document(const document_request& request) -> document_symbols {
    auto options = options_;
    const auto path = uri_path(request.uri);
    if (!path.empty()) options.source_path = path;
    // A header that is open is read from its text. Each path looked at is
    // kept, so that opening a header there translates this document again.
    auto searched = std::vector<std::string>{};
    options.read_file = [this, uri = request.uri, &searched](const std::string& header)
        -> std::optional<std::string> {
        const auto key = canonical_path(header);
        searched.push_back(key);
        for (const auto& [other, open] : documents_) {
            if (other != uri && !open.path.empty() && open.path == key) return open.source;
        }
        return std::nullopt;
    };
    auto translated = translate(request.source, options);
    auto& document = documents_[request.uri];
    document.version = request.version;
    document.source = request.source;
    document.path = path.empty() ? std::string{} : canonical_path(path);
    document.headers = std::move(searched);
    document.program = std::move(translated.program);
    document.diagnostics = std::move(translated.diagnostics);
    try {
        document.definitions = further_definitions(document.program, translated.tokens,
                                                   request.source, options_);
    }
    catch (...) {
        document.definitions.clear();
    }
    document.symbols = document_symbols{.version = request.version, .symbols = {}};
    // The names the source declares: not block scopes, function expressions,
    // or what a metafunction or the translator generates.
    for (const auto& value : document.program.symbols) {
        if (value.id != invalid_symbol && !value.generated && !value.included &&
            !value.name.empty() &&
            !value.name.starts_with(generated_name_prefix)) {
            document.symbols.symbols.push_back({value.name, value.id, value.kind, value.span});
        }
    }
    // In source order, which a function expression's parameters, declared
    // after the declarations that enclose it, would not follow.
    std::ranges::stable_sort(document.symbols.symbols, {}, [](const auto& value) {
        return std::pair{value.span.begin.line, value.span.begin.column};
    });
    return document.symbols;
}

auto language_server::dependents(const std::string& uri) const -> std::vector<std::string> {
    auto result = std::vector<std::string>{};
    const auto found = documents_.find(uri);
    const auto file = uri_path(uri);
    const auto path = found != documents_.end() ? found->second.path
        : file.empty() ? std::string{} : canonical_path(file);
    if (path.empty()) return result;
    for (const auto& [other, open] : documents_) {
        if (other != uri && std::ranges::find(open.headers, path) != open.headers.end()) {
            result.push_back(other);
        }
    }
    return result;
}

auto language_server::document_text(const std::string& uri) const
    -> std::optional<std::pair<std::uint64_t, std::string>> {
    const auto found = documents_.find(uri);
    if (found == documents_.end()) return std::nullopt;
    return std::pair{found->second.version, found->second.source};
}

auto language_server::close_document(const std::string& uri) -> void {
    documents_.erase(uri);
}

auto language_server::symbols(const std::string& uri) const -> const document_symbols& {
    static const auto empty = document_symbols{};
    const auto found = documents_.find(uri);
    return found != documents_.end() ? found->second.symbols : empty;
}

auto language_server::diagnostics(const std::string& uri, std::uint64_t version) const
    -> std::vector<diagnostic> {
    const auto found = documents_.find(uri);
    if (found == documents_.end() || found->second.version != version) return {};
    return found->second.diagnostics;
}

auto language_server::goto_definition(const std::string& uri, std::uint64_t version,
                                      source_position position) const -> definition_response {
    const auto found = documents_.find(uri);
    if (found == documents_.end() || found->second.version != version) return {};
    const auto& program = found->second.program;
    const auto key = [](source_position at) { return std::pair{at.line, at.column}; };
    const auto contains = [&](const source_span& span) {
        return !(key(position) < key(span.begin) || key(span.end) < key(position));
    };
    // A definition in a header is in the first open document at its path,
    // whose text the translation read, if one is.
    const auto located = [&](definition_response definition) {
        if (definition.path.empty()) return definition;
        const auto open = std::ranges::find(documents_, definition.path,
            [](const auto& value) -> const std::string& { return value.second.path; });
        definition.uri = open != documents_.end() ? open->first : file_uri(definition.path);
        return definition;
    };
    for (const auto& [use, definition] : found->second.definitions) {
        if (contains(use)) return definition ? located(*definition) : definition_response{};
    }
    // The innermost reference at `position`, such as `a` in `a::b`.
    const symbol_reference* innermost = nullptr;
    for (const auto& reference : program.references) {
        if (!contains(reference.span)) continue;
        if (innermost == nullptr || key(innermost->span.begin) < key(reference.span.begin) ||
            key(reference.span.end) < key(innermost->span.end)) {
            innermost = &reference;
        }
    }
    if (innermost != nullptr) {
        if (const auto* symbol = find_symbol(program, innermost->symbol)) {
            return located(definition_of(program, *symbol));
        }
    }
    return {};
}

}
