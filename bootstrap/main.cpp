#include "backend/llvm_backend.hpp"
#include "frontend/lexer.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/semantic.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <exception>
#include <string>
#include <string_view>

int main(int argc, char** argv) {
    if (argc != 2 && argc != 4) {
        std::cerr << "Usage: Catalyst <source.cb> [-o <output>]\n";
        return 2;
    }

    const std::filesystem::path input_path = argv[1];

    std::filesystem::path output_path = input_path;
#if defined(_WIN32)
    output_path.replace_extension(".exe");
#else
    output_path.replace_extension();
#endif

    if (argc == 4) {
        if (std::string_view(argv[2]) != "-o") {
            std::cerr << "Expected -o before the output path\n";
            return 2;
        }
        output_path = argv[3];
    }

    std::ifstream input = std::ifstream(input_path, std::ios::binary);
    if (!input) {
        std::cerr << "Could not open source file: " << input_path.string() << '\n';
        return 1;
    }

    const std::string source = std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    const char* stage = "lexing";
    try {
        const auto tokens = frontend::lex(source);

        stage = "parsing";
        auto parsed = intermediate::parse_cinnabar(tokens);

        core::render_diagnostics(source, parsed.diagnostics, std::cerr);
        if (parsed.diagnostics.has_errors()) {
            return 1;
        }

        stage = "semantic analysis";
        const core::Diagnostics semantic_diagnostics = intermediate::analyze(parsed.ast, tokens);
        core::render_diagnostics(source, semantic_diagnostics, std::cerr);
        if (semantic_diagnostics.has_errors()) {
            return 1;
        }

        stage = "code generation";
        auto compilation = backend::compile(parsed, tokens, output_path);

        if (!compilation) {
            std::cerr << "error: " << compilation.error().message() << '\n';
            return 1;
        }

        std::cout << "Wrote " << output_path.string() << '\n';
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "error: compiler failure during " << stage << ": " << exception.what() << '\n';
        return 1;
    }
}
