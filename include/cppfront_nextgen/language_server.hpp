#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cppfront_nextgen/ir.hpp>
#include <cppfront_nextgen/options.hpp>

namespace cppfront_nextgen {

struct document_symbol final {
    std::string name;
    symbol_id id = invalid_symbol;
    declaration_kind kind = declaration_kind::object;
    source_span span;
};

struct document_symbols final {
    std::uint64_t version = 0;
    std::vector<document_symbol> symbols;
};

struct definition_response final {
    bool found = false;
    source_span span;
    // A definition in an included header: the header's canonical path, and
    // its URI, that of the open document at that path or else a `file:` URI.
    std::string path;
    std::string uri;
};

struct document_request final {
    std::string uri;
    std::uint64_t version = 0;
    std::string source;
};

// The path of a `file:` URI, percent-decoded, or empty for another URI.
[[nodiscard]] auto uri_path(std::string_view uri) -> std::string;

class language_server final {
public:
    language_server() = default;
    // Documents are translated with `options`, such as its experiments and
    // include directories. A document whose URI is a `file:` URI is at its
    // path, and a header it includes that is open is read from its text.
    explicit language_server(translation_options options) : options_{std::move(options)} {}

    auto open_document(const document_request& request) -> document_symbols;
    // The open documents, other than `uri`, whose translation read the
    // document or file `uri` as an included header, or looked for one at its
    // path, which a change to it changes.
    [[nodiscard]] auto dependents(const std::string& uri) const -> std::vector<std::string>;
    // The version and text of an open document.
    [[nodiscard]] auto document_text(const std::string& uri) const
        -> std::optional<std::pair<std::uint64_t, std::string>>;
    auto close_document(const std::string& uri) -> void;
    [[nodiscard]] auto symbols(const std::string& uri) const -> const document_symbols&;
    [[nodiscard]] auto diagnostics(const std::string& uri, std::uint64_t version) const
        -> std::vector<diagnostic>;
    [[nodiscard]] auto goto_definition(const std::string& uri, std::uint64_t version,
                                       source_position position) const -> definition_response;

private:
    struct document final {
        std::uint64_t version = 0;
        std::string source;
        // The path of a `file:` URI's document, and the paths its
        // translation looked for headers at, each as `canonical_path` gives it.
        std::string path;
        std::vector<std::string> headers;
        ir_program program;
        document_symbols symbols;
        std::vector<diagnostic> diagnostics;
        // The names whose definitions the references do not give, each with
        // its definition, or none for a name that declares one.
        std::vector<std::pair<source_span, std::optional<definition_response>>> definitions;
    };
    translation_options options_;
    std::map<std::string, document> documents_;
};
}
