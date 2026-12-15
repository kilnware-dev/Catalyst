#include "core/diagnostic.hpp"
#include "frontend/source.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("diagnostics keep gutters aligned across blank context lines") {
    const std::string source = "include \"std.cb\";\n\nfn main() -> i32 {\n    return (89;\n}\n";
    const usize error_offset = source.find("89");
    core::Diagnostics diagnostics{};
    diagnostics.errors.emplace_back(core::ErrorCode::UnexpectedToken,
                                    SourceSpan{error_offset, 2, frontend::SourceFile::ID{1}},
                                    "unexpected token; expected ')'");
    core::DiagnosticOptions options{};
    options.color_depth = core::DiagnosticColorDepth::ansi16;

    const std::string rendered = core::render_diagnostics(source, "sample.cb", diagnostics, options);

    REQUIRE(rendered.find("sample.cb(4,13): error CAT1001") != std::string::npos);
    REQUIRE(rendered.find(" 2  │ ") != std::string::npos);
    REQUIRE(rendered.find(" 3  │ fn main() -> i32 {") != std::string::npos);
    REQUIRE(rendered.find(" 4  │     return (89;") != std::string::npos);
    REQUIRE(rendered.find("\x1b[31m‾‾\x1b[0m") != std::string::npos);
}
