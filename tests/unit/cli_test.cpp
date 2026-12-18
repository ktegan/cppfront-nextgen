#include <catch2/catch_all.hpp>
#include "test_support.hpp"

#include <cppfront_nextgen/token.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <string>

#if CPPFRONT_NEXTGEN_POSIX_PROCESS

namespace {

auto run_cli(const std::filesystem::path& scratch, std::vector<std::string> arguments)
    -> test_support::process_result {
    arguments.insert(arguments.begin(), CPPFRONT_NEXTGEN_CLI);
    return test_support::run_process(arguments, scratch, std::chrono::seconds{10});
}

// The opening of the guard of the `.h2` input at `path` with `text`, whose
// file name is spelled `name` in the guard.
auto guard_opening(std::string_view name, std::string_view path, std::string_view text)
    -> std::string {
    auto guard = std::string{name} + "_";
    for (const auto value : cppfront_nextgen::file_hash(path, text)) {
        guard += static_cast<char>(std::toupper(static_cast<unsigned char>(value)));
    }
    guard += "_CPP2";
    return "#ifndef " + guard + "\n#define " + guard + "\n";
}

}

TEST_CASE("CLI rejects malformed worker counts", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    test_support::write_file(input, "main: () -> int = { return 0; }\n");

    for (const auto& value : {"2x", "-1", "0"}) {
        CAPTURE(value);
        const auto result = run_cli(scratch, {"-j", value, input.string()});
        CHECK(result.exit_status == 1);
        CHECK(result.output.find("-j requires a positive integer") != std::string::npos);
    }
}

TEST_CASE("CLI reports a worker count out of range", "[cli][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    test_support::write_file(input, "main: () -> int = { return 0; }\n");

    const auto result = run_cli(scratch, {"-j", "99999999999", input.string()});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find("-j 99999999999 is out of range") != std::string::npos);
}

TEST_CASE("CLI rejects output paths that refer to the input file", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto source = std::string{"main: () -> int = { return 0; }\n"};
    test_support::write_file(input, source);

    const auto result = run_cli(scratch, {input.string(), "-o", input.string()});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find("is the input file") != std::string::npos);
    CHECK(test_support::read_file(input) == source);
}

TEST_CASE("CLI writes the default output in the current directory", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto sources = scratch / "sources";
    std::filesystem::create_directory(sources);
    test_support::write_file(sources / "input.cpp2", "main: () -> int = { return 0; }\n");
    test_support::write_file(sources / "lib.h2", "f: () -> int = 1;\n");
    test_support::write_file(sources / "input", "main: () -> int = { return 0; }\n");

    const auto result = run_cli(scratch, {"-cwd", scratch.string(),
        "sources/input.cpp2", "sources/lib.h2"});
    CHECK(result.exit_status == 0);
    CHECK(result.output == "sources/input.cpp2... ok (all Cpp2, passes safety checks)\n\n"
                           "sources/lib.h2... ok (all Cpp2, passes safety checks)\n\n");
    CHECK_FALSE(test_support::read_file(scratch / "input.cpp").empty());
    const auto header = test_support::read_file(scratch / "lib.h");
    CHECK(header.starts_with(
        guard_opening("LIB_2EH2", "sources/lib.h2", "f: () -> int = 1;\n")));
    CHECK(header.ends_with("#endif\n"));

    test_support::write_file(sources / "3d.h2", "f: () -> int = 1;\n");
    CHECK(run_cli(scratch, {"-cwd", scratch.string(), "sources/3d.h2"}).exit_status == 0);
    CHECK(test_support::read_file(scratch / "3d.h").starts_with(
        guard_opening("_33D_2EH2", "sources/3d.h2", "f: () -> int = 1;\n")));

    const auto rejected = run_cli(scratch, {"-cwd", sources.string(), "input"});
    CHECK(rejected.exit_status == 1);
    CHECK(rejected.output.find("error: source filename must end with .cpp2 or .h2") !=
          std::string::npos);
}

TEST_CASE("CLI gives a .h2 input a distinct header guard for every output name", "[cli][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    test_support::write_file(scratch / "a-b.h2", "f: () -> int = 1;\n");
    test_support::write_file(scratch / "a_b.h2", "g: () -> int = 2;\n");
    CHECK(run_cli(scratch, {"-cwd", scratch.string(), "a-b.h2", "a_b.h2"}).exit_status ==
          0);
    const auto a_b = guard_opening("A_2DB_2EH2", "a-b.h2", "f: () -> int = 1;\n");
    CHECK(test_support::read_file(scratch / "a-b.h").starts_with(a_b));
    CHECK(test_support::read_file(scratch / "a_b.h").starts_with(
        guard_opening("A_5FB_2EH2", "a_b.h2", "g: () -> int = 2;\n")));
    // An output not named `x.h` is a header too, with inline definitions.
    CHECK(run_cli(scratch, {"-cwd", scratch.string(), "a-b.h2", "-o", "x.hpp"})
              .exit_status == 0);
    const auto header = test_support::read_file(scratch / "x.hpp");
    CHECK(header.starts_with(a_b));
    CHECK(header.find("inline auto f()") != std::string::npos);
    // One name in two directories, also with one text, has two guards.
    for (const auto* directory : {"d1", "d2"}) {
        std::filesystem::create_directory(scratch / directory);
        test_support::write_file(scratch / directory / "x.h2", "f: () -> int = 1;\n");
        CHECK(run_cli(scratch, {"-cwd", scratch.string(), std::string{directory} + "/x.h2",
                                "-o", std::string{directory} + "/x.h"}).exit_status == 0);
        CHECK(test_support::read_file(scratch / directory / "x.h").starts_with(
            guard_opening("X_2EH2", std::string{directory} + "/x.h2", "f: () -> int = 1;\n")));
    }
    CHECK(guard_opening("X_2EH2", "d1/x.h2", "") != guard_opening("X_2EH2", "d2/x.h2", ""));
}

TEST_CASE("CLI rejects a directory as its input", "[cli][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    std::filesystem::create_directory(scratch / "dir.cpp2");
    const auto result = run_cli(scratch, {"-cwd", scratch.string(), "dir.cpp2"});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find("dir.cpp2: error: input is a directory: dir.cpp2") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(scratch / "dir.cpp"));
}

TEST_CASE("CLI removes the output of an earlier translation when one fails", "[cli][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto directory = scratch.string();
    test_support::write_file(scratch / "x.cpp2", "main: () -> int = 1;\n");
    CHECK(run_cli(scratch, {"-cwd", directory, "x.cpp2", "-source-map", "x.map", "-MF", "x.d"})
              .exit_status == 0);
    CHECK(std::filesystem::exists(scratch / "x.cpp"));
    CHECK(std::filesystem::exists(scratch / "x.map"));
    CHECK(std::filesystem::exists(scratch / "x.d"));
    // The source map and dependency file are removed with the output.
    test_support::write_file(scratch / "x.cpp2", "main: () = { x := ; }\n");
    CHECK(run_cli(scratch, {"-cwd", directory, "x.cpp2", "-source-map", "x.map", "-MF", "x.d"})
              .exit_status == 1);
    CHECK_FALSE(std::filesystem::exists(scratch / "x.cpp"));
    CHECK_FALSE(std::filesystem::exists(scratch / "x.map"));
    CHECK_FALSE(std::filesystem::exists(scratch / "x.d"));
    // A missing input, or an output that is the input, removes nothing.
    test_support::write_file(scratch / "y.cpp", "int y;\n");
    CHECK(run_cli(scratch, {"-cwd", directory, "y.cpp2"}).exit_status == 1);
    CHECK(std::filesystem::exists(scratch / "y.cpp"));
    CHECK(run_cli(scratch, {"-cwd", directory, "x.cpp2", "-o", "x.cpp2"}).exit_status == 1);
    CHECK(std::filesystem::exists(scratch / "x.cpp2"));
}

TEST_CASE("CLI rejects two inputs with the same output path", "[cli][review]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    for (const auto* directory : {"1", "2"}) {
        std::filesystem::create_directory(scratch / ("d" + std::string{directory}));
        test_support::write_file(scratch / ("d" + std::string{directory}) / "x.cpp2",
                                 std::string{"main: () -> int = "} + directory + ";\n");
    }
    const auto result = run_cli(scratch, {"-cwd", scratch.string(), "d1/x.cpp2", "d2/x.cpp2"});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find("d1/x.cpp2... ok") != std::string::npos);
    CHECK(result.output.find("d2/x.cpp2: error: output path x.cpp is also the output of d1/x.cpp2") !=
          std::string::npos);
    CHECK(test_support::read_file(scratch / "x.cpp").find("return 1;") != std::string::npos);
}

TEST_CASE("CLI rejects unknown and ambiguous flags as upstream", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto unknown = run_cli(scratch, {"--bad-option", "x.cpp2"});
    CHECK(unknown.exit_status == 1);
    CHECK(unknown.output == "--bad-option - unknown compiler flag name (try -help)\n");

    const auto ambiguous = run_cli(scratch, {"-ver", "x.cpp2"});
    CHECK(ambiguous.exit_status == 1);
    CHECK(ambiguous.output == "-ver - ambiguous compiler flag name, did you mean one of these?\n"
                              "  -vers[ion]\n  -verb[ose]\n");

    const auto lone = run_cli(scratch, {"-", "x.cpp2"});
    CHECK(lone.exit_status == 1);
    CHECK(lone.output == "- - missing compiler flag name (try -help)\n");

    const auto unsupported = run_cli(scratch, {"-debug", "x.cpp2"});
    CHECK(unsupported.exit_status == 1);
    CHECK(unsupported.output.find("-debug is not supported") != std::string::npos);

    const auto missing = run_cli(scratch, {"x.cpp2", "-o"});
    CHECK(missing.exit_status == 1);
    CHECK(missing.output.find("missing argument to option -o") != std::string::npos);

    CHECK(run_cli(scratch, {}).exit_status == 1);
    CHECK(run_cli(scratch, {"-vers"}).exit_status == 0);
    CHECK(run_cli(scratch, {"-?"}).output.find("-o[utput] filename") != std::string::npos);
}

TEST_CASE("CLI reports diagnostics in upstream's formats", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "bad.cpp2";
    test_support::write_file(input, "main: () = {\n    x := ;\n}\n");
    const auto name = input.string();

    const auto result = run_cli(scratch, {name, "-o", (scratch / "bad.cpp").string()});
    CHECK(result.exit_status == 1);
    CHECK(result.output.starts_with(name + "...\n" + name + "(2,"));
    CHECK(result.output.find("): error: ") != std::string::npos);
    CHECK(result.output.ends_with("\n\n"));

    const auto colon = run_cli(scratch, {"-fo", "-q", name, "-o",
        (scratch / "bad.cpp").string()});
    CHECK(colon.output.starts_with("\n" + name + ":2:"));
}

TEST_CASE("CLI prints warnings after the status line and succeeds", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "warn.cpp2";
    const auto output = (scratch / "warn.cpp").string();
    test_support::write_file(input,
        "P: type = { public name: std::string = (); }\n"
        "f: (move p: P) = { x := p.name; y := p.name; }\n");
    const auto name = input.string();
    const auto warning = name + "(2,20): warning: 'p.name' is copied, not moved";

    const auto result = run_cli(scratch, {name, "-o", output});
    CHECK(result.exit_status == 0);
    CHECK(result.output.starts_with(name + "... ok (all Cpp2, passes safety checks)\n" + warning));
    CHECK(result.output.ends_with("to move it\n\n"));
    CHECK_FALSE(test_support::read_file(output).empty());

    const auto pure = run_cli(scratch, {"-p", "-q", name, "-o", output});
    CHECK(pure.exit_status == 0);
    CHECK(pure.output.starts_with(warning));
}

TEST_CASE("CLI applies upstream's output flags", "[cli][options]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto output = scratch / "output.cpp";
    test_support::write_file(input, "f: () -> bool = 1 < 2 <= 3;\n");
    const auto translate = [&](std::vector<std::string> flags) {
        flags.insert(flags.end(), {"-q", input.string(), "-o", output.string()});
        const auto result = run_cli(scratch, flags);
        CHECK(result.exit_status == 0);
        CHECK(result.output.empty());
        return test_support::read_file(output);
    };

    const auto plain = translate({});
    CHECK(plain.find("#line 1 \"" + input.string() + "\"") != std::string::npos);
    CHECK(plain.find("cpp2::impl::cmp_less(_0,_1)") != std::string::npos);
    CHECK(plain.find("CPP2_INCLUDE_STD") == std::string::npos);
    CHECK(translate({"-clean-cpp1"}).find("#line") == std::string::npos);
    CHECK(translate({"-no-comparison-checks"}).find("_0<_1 && _1<=_2") != std::string::npos);
    CHECK(translate({"-include-std"}).find("#define CPP2_INCLUDE_STD         Yes\n") !=
          std::string::npos);
    CHECK(translate({"-im"}).find("#define CPP2_IMPORT_STD          Yes\n") != std::string::npos);
    CHECK(translate({"-im", "-in"}).find("CPP2_IMPORT_STD") == std::string::npos);
    CHECK(translate({"-emit-cppfront-info"}).starts_with("// Generated by cppfront-nextgen "));

    const auto relative = run_cli(scratch, {"-q", "-cwd", scratch.string(),
        "-line-paths", "input.cpp2", "-o", "output.cpp"});
    CHECK(relative.exit_status == 0);
    CHECK(test_support::read_file(output).find("#line 1 \"" +
        std::filesystem::absolute(input).string() + "\"") != std::string::npos);

    const auto to_stdout = run_cli(scratch, {input.string(), "-o", "stdout"});
    CHECK(to_stdout.exit_status == 0);
    CHECK(to_stdout.output.find("auto f() -> bool") != std::string::npos);
    CHECK(to_stdout.output.find("... ok") == std::string::npos);
}

TEST_CASE("CLI -pure-cpp2 rejects Cpp1 lines", "[cli][options]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto output = (scratch / "out.cpp").string();
    test_support::write_file(input, "// comment\nmain: () = { }\n\nint f();\n");
    const auto result = run_cli(scratch, {"-p", input.string(), "-o", output});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find(input.string() +
        "(4,1): error: pure-cpp2 switch disables Cpp1 syntax") != std::string::npos);

    // As upstream, a leading `#include` is Cpp1 syntax only in a file with Cpp2 code.
    test_support::write_file(input, "#include <vector>\nmain: () = { }\n");
    CHECK(run_cli(scratch, {"-p", input.string(), "-o", output}).output.find(
        "(1,1): error: pure-cpp2 switch disables Cpp1 syntax") != std::string::npos);
    test_support::write_file(input, "#include <vector>\n");
    CHECK(run_cli(scratch, {"-p", input.string(), "-o", output}).output.find(
        "(1,1): error: pure-cpp2 switch disables the preprocessor") != std::string::npos);

    test_support::write_file(input, "main: () = { }\n");
    const auto pure = run_cli(scratch, {"-p", input.string(), "-o", output});
    CHECK(pure.exit_status == 0);
    CHECK(test_support::read_file(output).find("#define CPP2_IMPORT_STD") != std::string::npos);
}

TEST_CASE("CLI -pure-cpp2 rejects a .h2 input, whatever the output name", "[cli][options][review]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto source = scratch / "input.cpp2";
    const auto header = scratch / "lib.h2";
    test_support::write_file(source, "main: () = { }\n");
    test_support::write_file(header, "f: () -> int = 1;\n");
    CHECK(run_cli(scratch, {"-p", source.string(), "-o", (scratch / "bench").string()})
              .exit_status == 0);
    const auto rejected = run_cli(scratch, {"-p", header.string(), "-o",
                                            (scratch / "lib.cpp").string()});
    CHECK(rejected.exit_status == 1);
    CHECK(rejected.output.find("-pure-cpp2 is not supported for headers") != std::string::npos);
}

TEST_CASE("CLI writes a source map", "[cli][source-map]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto output = scratch / "output.cpp";
    const auto map = scratch / "output.map";
    test_support::write_file(input, "\nmain: () -> int = {\n    return 0;\n}\n");
    const auto result = run_cli(scratch, {"-q", "-clean-cpp1", input.string(), "-o",
        output.string(), "-source-map", map.string()});
    REQUIRE(result.exit_status == 0);
    const auto text = test_support::read_file(map);
    CHECK(text.starts_with("{\"version\":1,\"source\":\"" + input.string() +
                           "\",\"output\":\"" + output.string() + "\",\"lines\":["));
    // The definition's lines map to its source lines.
    CHECK(text.ends_with(",2,3,4]}\n"));
    const auto cpp1 = test_support::read_file(output);
    CHECK(std::count(text.begin(), text.end(), ',') ==
          std::count(cpp1.begin(), cpp1.end(), '\n') + 2);
}

TEST_CASE("CLI writes only the Cpp1 to stdout when an output goes there", "[cli][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto other = scratch / "other.cpp2";
    test_support::write_file(input, "p: @print type = { x: int = 1; }\nmain: () = { }\n");
    test_support::write_file(other, "f: () = { }\n");
    const auto stdout_of = [&](const std::string& command) {
        return test_support::run_process({"sh", "-c", "cd \"$3\" && " + command + " 2>/dev/null",
            CPPFRONT_NEXTGEN_CLI, input.string(), other.string(), scratch.string()},
            scratch, std::chrono::seconds{10});
    };
    for (const auto& command : {std::string{"exec \"$0\" stdin < \"$1\""},
                                std::string{"exec \"$0\" -o stdout \"$1\""},
                                std::string{"exec \"$0\" \"$2\" stdin < \"$1\""}}) {
        CAPTURE(command);
        const auto result = stdout_of(command);
        CHECK(result.exit_status == 0);
        CHECK(result.output.starts_with("#include \"cpp2util.h\""));
        CHECK(result.output.ends_with("auto main() -> int  {\n}\n"));
        CHECK(result.output.find("@print") == std::string::npos);
        CHECK(result.output.find(" ok ") == std::string::npos);
    }
}

TEST_CASE("CLI rejects a source map path that is the input or the output", "[cli][source-map][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto output = scratch / "input.cpp";
    const auto source = std::string{"main: () -> int = { return 0; }\n"};
    test_support::write_file(input, source);

    auto result = run_cli(scratch, {input.string(), "-source-map", input.string()});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find("source map path " + input.string() + " is the input file") !=
          std::string::npos);
    CHECK(test_support::read_file(input) == source);

    result = run_cli(scratch, {input.string(), "-o", output.string(), "-source-map",
                               (scratch / "." / "input.cpp").string()});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find("is also the output path") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(output));
}

TEST_CASE("CLI writes a source map or dependency file named stdout to the stream", "[cli][source-map][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto& root = scratch;
    test_support::write_file(root / "input.cpp2", "main: () = { }\n");
    const auto stdout_of = [&](const std::string& options) {
        return test_support::run_process({"sh", "-c",
            "cd \"$1\" && exec \"$0\" input.cpp2 " + options + " 2>/dev/null",
            CPPFRONT_NEXTGEN_CLI, root.string()}, root, std::chrono::seconds{10});
    };
    auto result = stdout_of("-s stdout");
    CHECK(result.exit_status == 0);
    CHECK(result.output.starts_with(R"({"version":1,"source":"input.cpp2","output":"input.cpp",)"));
    CHECK(std::filesystem::exists(root / "input.cpp"));
    result = stdout_of("-MF stdout");
    CHECK(result.exit_status == 0);
    CHECK(result.output == "input.cpp: input.cpp2\n");
    CHECK_FALSE(std::filesystem::exists(root / "stdout"));
    // Two outputs cannot share the stream.
    for (const auto& options : {std::vector<std::string>{"-o", "stdout", "-s", "stdout"},
                                std::vector<std::string>{"-MF", "stdout", "-s", "stdout"}}) {
        auto all = std::vector<std::string>{"-cwd", root.string(), "input.cpp2"};
        all.insert(all.end(), options.begin(), options.end());
        result = run_cli(scratch, all);
        CHECK(result.exit_status == 1);
        CHECK(result.output.find(" path stdout is also the ") != std::string::npos);
    }
}

TEST_CASE("CLI reads the arguments after -- as input files", "[cli][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    test_support::write_file(scratch / "-input.cpp2", "main: () -> int = { return 0; }\n");

    auto result = run_cli(scratch, {"-cwd", scratch.string(), "--", "-input.cpp2"});
    CHECK(result.exit_status == 0);
    CHECK(std::filesystem::exists(scratch / "-input.cpp"));
    result = run_cli(scratch, {"-cwd", scratch.string(), "-input.cpp2"});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find("unknown compiler flag name") != std::string::npos);
}

TEST_CASE("CLI can disable integer division checks", "[cli][division][options]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto output = scratch / "output.cpp";
    test_support::write_file(input,
        "main: () -> int = { divisor := 0; return 12 / divisor; }\n");

    const auto checked = run_cli(scratch, {input.string(), "-o", output.string()});
    REQUIRE(checked.exit_status == 0);
    CHECK(test_support::read_file(output).find("CPP2_ASSERT_NOT_ZERO") != std::string::npos);

    const auto unchecked = run_cli(scratch,
        {"-no-div-zero-checks", input.string(), "-o", output.string()});
    REQUIRE(unchecked.exit_status == 0);
    CHECK(test_support::read_file(output).find("CPP2_ASSERT_NOT_ZERO") == std::string::npos);
}

TEST_CASE("CLI can disable subscript and null-dereference checks", "[cli][options][mixed]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto output = scratch / "output.cpp";
    test_support::write_file(input, "f: (v: std::vector<int>, p: *int) -> int = v[1] + p*;\n");

    const auto checked = run_cli(scratch, {input.string(), "-o", output.string()});
    REQUIRE(checked.exit_status == 0);
    CHECK(test_support::read_file(output).find(
        "CPP2_ASSERT_IN_BOUNDS_LITERAL(v, 1) + *cpp2::impl::assert_not_null(p)") != std::string::npos);

    const auto unchecked = run_cli(scratch,
        {"-no-s", "-no-null-checks", input.string(), "-o", output.string()});
    REQUIRE(unchecked.exit_status == 0);
    CHECK(test_support::read_file(output).find("v[1] + *p") != std::string::npos);
}

TEST_CASE("CLI propagates restricted-runtime options", "[cli][options][exceptions][rtti]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    const auto output = scratch / "output.cpp";
    test_support::write_file(input, "main: () -> int = { return 0; }\n");

    const auto result = run_cli(scratch,
        {"-fno-exceptions", "-fno-rtti", input.string(), "-o", output.string()});
    REQUIRE(result.exit_status == 0);
    const auto cpp1 = test_support::read_file(output);
    const auto exceptions = cpp1.find("#define CPP2_NO_EXCEPTIONS");
    const auto rtti = cpp1.find("#define CPP2_NO_RTTI");
    const auto include = cpp1.find("#include \"cpp2util.h\"");
    REQUIRE(exceptions != std::string::npos);
    REQUIRE(rtti != std::string::npos);
    REQUIRE(include != std::string::npos);
    CHECK(exceptions < include);
    CHECK(rtti < include);
}

TEST_CASE("CLI writes to a device such as /dev/null", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    test_support::write_file(input, "main: () -> int = { return 0; }\n");

    const auto result = run_cli(scratch, {input.string(), "-o", "/dev/null"});
    CHECK(result.exit_status == 0);
    CHECK(result.output.find("could not open") == std::string::npos);
}

TEST_CASE("CLI writes through a symbolic link and leaves other files alone", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    test_support::write_file(input, "main: () -> int = { return 0; }\n");
    const auto target = scratch / "target.cpp";
    const auto link = scratch / "link.cpp";
    test_support::write_file(target, "old\n");
    std::filesystem::create_symlink("target.cpp", link);
    test_support::write_file(scratch / "link.cpp.tmp", "keep\n");
    test_support::write_file(scratch / "target.cpp.tmp", "keep\n");

    const auto result = run_cli(scratch, {input.string(), "-o", link.string()});
    CHECK(result.exit_status == 0);
    CHECK(std::filesystem::is_symlink(link));
    CHECK(test_support::read_file(target).find("auto main() -> int") != std::string::npos);
    CHECK(test_support::read_file(scratch / "link.cpp.tmp") == "keep\n");
    CHECK(test_support::read_file(scratch / "target.cpp.tmp") == "keep\n");
    CHECK(std::count_if(std::filesystem::directory_iterator{scratch},
                        std::filesystem::directory_iterator{}, [](const auto& entry) {
                            return entry.path().extension() == ".tmp";
                        }) == 2);
}

TEST_CASE("CLI keeps an output file's mode and links, and writes it in a read-only directory",
          "[cli][review]") {
    namespace fs = std::filesystem;
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto input = scratch / "input.cpp2";
    test_support::write_file(input, "main: () -> int = { return 0; }\n");
    const auto written = [](const fs::path& path) {
        return test_support::read_file(path).find("auto main() -> int") != std::string::npos;
    };

    const auto executable = scratch / "mode.cpp";
    test_support::write_file(executable, "old\n");
    fs::permissions(executable, fs::perms::owner_all | fs::perms::group_read);
    CHECK(run_cli(scratch, {input.string(), "-o", executable.string()}).exit_status == 0);
    CHECK(written(executable));
    CHECK(fs::status(executable).permissions() == (fs::perms::owner_all | fs::perms::group_read));

    const auto linked = scratch / "linked.cpp";
    const auto other = scratch / "other.cpp";
    test_support::write_file(linked, "old\n");
    fs::create_hard_link(linked, other);
    CHECK(run_cli(scratch, {input.string(), "-o", linked.string()}).exit_status == 0);
    CHECK(written(other));

    const auto locked = scratch / "locked";
    fs::create_directory(locked);
    const auto inside = locked / "out.cpp";
    test_support::write_file(inside, "old\n");
    fs::permissions(locked, fs::perms::owner_read | fs::perms::owner_exec);
    const auto result = run_cli(scratch, {input.string(), "-o", inside.string()});
    fs::permissions(locked, fs::perms::owner_all);
    CHECK(result.exit_status == 0);
    CHECK(written(inside));
}

TEST_CASE("CLI searches -I directories for headers and writes a dependency file", "[cli][headers]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto& root = scratch;
    std::filesystem::create_directories(root / "inc one");
    std::filesystem::create_directories(root / "inc2");
    test_support::write_file(root / "main.cpp2",
                             "#include \"a.h2\"\n#include \"b.h2\"\nmain: () = { }\n");
    test_support::write_file(root / "inc one" / "a.h2", "a: () = { }\n");
    test_support::write_file(root / "inc2" / "b.h2", "#include \"a.h2\"\nb: () = { }\n");
    auto result = run_cli(scratch, {"-cwd", root.string(), "main.cpp2"});
    CHECK(result.exit_status == 1);
    CHECK(result.output.find("main.cpp2(1,10): error: cannot find the header \"a.h2\" "
                             "(searched a.h2)") != std::string::npos);
    result = run_cli(scratch, {"-cwd", root.string(), "-I", "inc one", "-Iinc2", "main.cpp2",
                               "-MF", "main.d"});
    CHECK(result.exit_status == 0);
    CHECK(test_support::read_file(root / "main.d") ==
          "main.cpp: main.cpp2 \\\n  inc\\ one/a.h2 \\\n  inc2/b.h2\n"
          "\ninc\\ one/a.h2:\n\ninc2/b.h2:\n");
    // The rule's target is an output file, not stdout.
    for (const auto& to_stdout : {std::vector<std::string>{"main.cpp2", "-o", "stdout"},
                                  std::vector<std::string>{"stdin"}}) {
        auto all = std::vector<std::string>{"-cwd", root.string(), "-MF", "main.d"};
        all.insert(all.end(), to_stdout.begin(), to_stdout.end());
        result = run_cli(scratch, all);
        CHECK(result.exit_status == 1);
        CHECK(result.output.find("-MF requires an output file, not stdout") != std::string::npos);
    }
    CHECK(run_cli(scratch, {"-cwd", root.string(), "main.cpp2", "-MF", "main.cpp2"})
              .output.find("dependency file path main.cpp2 is the input file") != std::string::npos);
    CHECK(run_cli(scratch, {"-cwd", root.string(), "main.cpp2", "main.cpp2", "-MF", "x.d"})
              .output.find("-MF requires exactly one input file") != std::string::npos);
    // A failed translation removes the dependency file.
    CHECK(std::filesystem::exists(root / "main.d"));
    CHECK(run_cli(scratch, {"-cwd", root.string(), "main.cpp2", "-MF", "main.d"}).exit_status == 1);
    CHECK_FALSE(std::filesystem::exists(root / "main.d"));
}

TEST_CASE("CLI neither replaces nor removes a header that the input includes", "[cli][headers][hunt]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto& root = scratch;
    std::filesystem::create_directories(root / "inc");
    test_support::write_file(root / "main.cpp2", "#include \"a.h2\"\nmain: () = { }\n");
    test_support::write_file(root / "bad.cpp2", "#include \"a.h2\"\nmain: () = { x: int; }\n");
    test_support::write_file(root / "inc" / "a.h2", "a: () = { }\n");
    for (const auto& [arguments, message] : std::vector<std::pair<std::vector<std::string>, std::string>>{
             {{"main.cpp2", "-o", "inc/a.h2"}, "output path inc/a.h2 is a header"},
             {{"main.cpp2", "-MF", "./inc/a.h2"}, "dependency file path ./inc/a.h2 is a header"},
             {{"main.cpp2", "-source-map", "inc/a.h2"}, "source map path inc/a.h2 is a header"},
             {{"bad.cpp2", "-o", "inc/a.h2"}, "local variable x is never initialized"},
             {{"bad.cpp2", "-MF", "inc/a.h2"}, "local variable x is never initialized"},
             {{"bad.cpp2", "-source-map", "./inc/a.h2"}, "local variable x is never initialized"}}) {
        auto all = std::vector<std::string>{"-cwd", root.string(), "-Iinc"};
        all.insert(all.end(), arguments.begin(), arguments.end());
        const auto result = run_cli(scratch, all);
        CHECK(result.exit_status == 1);
        CHECK(result.output.find(message) != std::string::npos);
        CHECK(test_support::read_file(root / "inc" / "a.h2") == "a: () = { }\n");
    }
}

TEST_CASE("CLI -verbose ends the statistics' last line before the warnings", "[cli]") {
    const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
    const auto& root = scratch;
    test_support::write_file(root / "warn.cpp2",
        "P: type = { public name: std::string = (); }\n"
        "f: (move p: P) = { x := p.name; y := p.name; }\n");
    const auto result = run_cli(scratch, {"-cwd", root.string(), "-verbose", "warn.cpp2"});
    CHECK(result.exit_status == 0);
    INFO(result.output);
    const auto time = result.output.find("   Time ");
    REQUIRE(time != std::string::npos);
    const auto warning = result.output.find("warn.cpp2(2,20): warning: 'p.name' is copied");
    REQUIRE(warning != std::string::npos);
    CHECK(result.output.find('\n', time) + 1 == warning);
    CHECK(result.output.ends_with("to move it\n"));
}

TEST_CASE("a test's scratch directory and its process output files are removed", "[cli]") {
    auto removed = std::filesystem::path{};
    {
        const auto scratch = test_support::scratch_dir("cppfront-nextgen-cli");
        removed = scratch;
        REQUIRE(std::filesystem::is_directory(scratch));
        CHECK(run_cli(scratch, {"-version"}).exit_status == 0);
        CHECK(std::filesystem::is_empty(scratch));
    }
    CHECK_FALSE(std::filesystem::exists(removed));
}

#endif
