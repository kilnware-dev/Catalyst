#include "backend/llvm_backend.hpp"
#include "frontend/lexer.hpp"
#include "intermediate/expr/assignment.hpp"
#include "intermediate/expr/binary.hpp"
#include "intermediate/expr/call.hpp"
#include "intermediate/expr/external_function.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/expr/integer.hpp"
#include "intermediate/expr/name.hpp"
#include "intermediate/expr/return.hpp"
#include "intermediate/expr/string.hpp"
#include "intermediate/expr/unary.hpp"
#include "intermediate/expr/variable.hpp"
#include "intermediate/semantic.hpp"

#include <filesystem>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

using namespace intermediate;

namespace {
    class StageTimer {
      public:
        explicit StageTimer(std::string_view name) : name(name), start(std::chrono::steady_clock::now()) {}

        ~StageTimer() {
            const double elapsed = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
            std::cerr << "[timing] " << name << ": " << std::fixed << std::setprecision(2) << elapsed << " ms\n";
        }

      private:
        std::string_view name;
        std::chrono::steady_clock::time_point start;
    };
}

int run_compiler(int argc, char** argv) {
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

    StageTimer total_timer("total");
    std::ifstream input = std::ifstream(input_path, std::ios::binary);
    if (!input) {
        std::cerr << "Could not open source file: " << input_path.string() << '\n';
        return 1;
    }

    const std::string source = [&]() {
        StageTimer timer("source loading");
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }();
    const auto tokens = [&]() {
        StageTimer timer("lexing");
        return frontend::lex(source);
    }();

    auto parsed = [&]() {
        StageTimer timer("parsing");
        return intermediate::parse<IntegerExpr, StringExpr, NameExpr, CallExpr, BinaryExpr,
                                   UnaryExpr, AssignmentExpr, VariableDecl, ReturnStmt,
                                   FunctionDecl, ExternalFunctionDecl>(tokens);
    }();

    core::render_diagnostics(source, parsed.diagnostics, std::cerr);
    if (parsed.diagnostics.has_errors()) {
        return 1;
    }

    const core::Diagnostics semantic_diagnostics = [&]() {
        StageTimer timer("semantic analysis");
        return intermediate::analyze(parsed.ast, tokens);
    }();
    core::render_diagnostics(source, semantic_diagnostics, std::cerr);
    if (semantic_diagnostics.has_errors()) {
        return 1;
    }

    auto compilation = [&]() {
        StageTimer timer("code generation and linking");
        return backend::compile(parsed, tokens, output_path);
    }();

    if (!compilation) {
        std::cerr << "error: " << compilation.error().message() << '\n';
        return 1;
    }

    std::cout << "Wrote " << output_path.string() << '\n';
    return 0;
}

int main(int argc, char** argv) {
    try {
        return run_compiler(argc, argv);
    } catch (const std::exception& exception) {
        std::cerr << "error: compiler failure: " << exception.what() << '\n';
        return 1;
    }
}
