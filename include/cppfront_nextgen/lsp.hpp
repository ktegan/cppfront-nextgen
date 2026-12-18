#pragma once

#include <cstdint>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cppfront_nextgen/json.hpp>
#include <cppfront_nextgen/language_server.hpp>

// A Language Server Protocol adapter over `language_server`, speaking JSON-RPC
// 2.0 with full-document synchronization.
namespace cppfront_nextgen::lsp {

// The next `Content-Length` framed message, or nothing at the end of `input`
// or on a malformed header.
[[nodiscard]] auto read_message(std::istream& input) -> std::optional<std::string>;
auto write_message(std::ostream& output, std::string_view content) -> void;

// The 0-based UTF-16 offset of each 0-based byte offset in `line`, and of its
// end: a byte inside a character has the offset of its start. Bytes that are
// not valid UTF-8 count as one code unit each.
[[nodiscard]] auto utf16_offsets(std::string_view line) -> std::vector<std::uint32_t>;
// The 0-based UTF-16 offset of 1-based byte column `column` in `line`.
[[nodiscard]] auto utf16_offset(std::string_view line, std::uint32_t column) -> std::uint32_t;
// The 1-based byte column of 0-based UTF-16 offset `offset` in `line`. An
// offset inside a surrogate pair is the start of its character, and one past
// the end of the line is the end of the line.
[[nodiscard]] auto byte_column(std::string_view line, std::uint32_t offset) -> std::uint32_t;

class session final {
public:
    // The messages to send in reply to `message`: a response to a request,
    // and any notifications. With `more_input`, a document that the message
    // opens or changes is translated when the next message is handled, unless
    // that opens or changes documents too, so that only the latest text of
    // each document is translated.
    auto handle(std::string_view message, bool more_input = false) -> std::vector<std::string>;
    [[nodiscard]] auto exited() const noexcept -> bool { return exit_code_.has_value(); }
    // 0 after `shutdown` then `exit`, else 1.
    [[nodiscard]] auto exit_code() const noexcept -> int { return exit_code_.value_or(1); }

private:
    struct document final {
        std::uint64_t version = 0;
        std::vector<std::string> lines;
        // The `utf16_offsets` of each line, or none for an ASCII line, whose byte
        // and UTF-16 columns agree.
        std::vector<std::vector<std::uint32_t>> utf16;
        // Whether the text begins with a byte order mark, which the translator
        // skips and the client counts as a character of the first line.
        bool byte_order_mark = false;
    };

    // The lines of `text`, read as a document's.
    [[nodiscard]] static auto read_document(std::string_view text) -> document;
    auto dispatch(const std::string& method, const json::value& params,
                  std::vector<std::string>& notifications) -> json::value;
    // The replies to `message`, before pending documents are translated.
    auto respond(std::string_view message) -> std::vector<std::string>;
    // Records the text of an open document, which `translate_pending` translates.
    auto open(const std::string& uri, std::uint64_t version, std::string text) -> void;
    // Translates each document opened or changed since the last call and
    // publishes its diagnostics, then those of each open document that
    // includes one and was not translated after it, once.
    auto translate_pending(std::vector<std::string>& notifications) -> void;
    // Translates a document and publishes its diagnostics.
    auto translate(const std::string& uri, std::uint64_t version, std::string text,
                   std::vector<std::string>& notifications) -> void;
    // Translates an open document again, as the language server holds it.
    auto reopen(const std::string& uri, std::vector<std::string>& notifications) -> void;
    [[nodiscard]] auto to_lsp(const document& file, source_position position) const -> json::value;
    [[nodiscard]] auto to_lsp(const document& file, const source_span& span) const -> json::value;

    language_server server_;
    std::map<std::string, document> documents_;
    // The documents opened or changed and not yet translated, each with its text.
    std::vector<std::pair<std::string, std::string>> pending_;
    bool initialized_ = false;
    // The client registers file watchers dynamically.
    bool watch_headers_ = false;
    bool shutdown_ = false;
    std::optional<int> exit_code_;
};

// Serves `input` until `exit` or the end of input; returns the exit code.
auto run(std::istream& input, std::ostream& output) -> int;

}
