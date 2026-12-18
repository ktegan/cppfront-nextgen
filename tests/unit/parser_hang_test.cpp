#include <catch2/catch_all.hpp>
#include <cppfront_nextgen/pipeline.hpp>

#include <vector>

TEST_CASE("declaration punctuation has a fail-forward recovery limit", "[parser][recovery]") {
    const auto source = cppfront_nextgen::source_text::from_bytes("order == 6;\n");
    const auto tokens = cppfront_nextgen::tokenize(source, 1, source.lines().size() + 1);
    const auto parsed = cppfront_nextgen::parse_cpp2(source, tokens);

    CHECK_FALSE(parsed.diagnostics.empty());
}
