#include "backend/llvm/backend.hpp"
#include "frontend/lexer.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/semantic.hpp"

#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace {
    std::string path_to_utf8(const std::filesystem::path& path) {
        const std::u8string utf8 = path.u8string();
        return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    }

    class StageTimer {
      public:
        explicit StageTimer(std::string_view name) : name(name), start(std::chrono::steady_clock::now()) {}

        ~StageTimer() {
            const double elapsed =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            std::cerr << "[timing] " << name << ": " << std::fixed << std::setprecision(2) << elapsed << " ms\n";
        }

      private:
        std::string_view name;
        std::chrono::steady_clock::time_point start;
    };
} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
#else
int main(int argc, char** argv) {
#endif
    if (argc != 2 && argc != 4) {
        std::cerr << "Usage: Catalyst <source.cb> [-o <output>]\n";
        return 2;
    }

    const std::filesystem::path input_path = argv[1];
    const std::string source_filename = path_to_utf8(std::filesystem::absolute(input_path));

    std::filesystem::path output_path = input_path;
#if defined(_WIN32)
    output_path.replace_extension(".exe");
#else
    output_path.replace_extension();
#endif

    if (argc == 4) {
#if defined(_WIN32)
        if (std::wstring_view(argv[2]) != L"-o") {
#else
        if (std::string_view(argv[2]) != "-o") {
#endif
            std::cerr << "Expected -o before the output path\n";
            return 2;
        }
        output_path = argv[3];
    }

    std::ifstream input = std::ifstream(input_path, std::ios::binary);
    if (!input) {
        std::cerr << "Could not open source file: " << path_to_utf8(input_path) << '\n';
        return 1;
    }

    StageTimer total_timer("total");
    const std::string source = [&]() {
        StageTimer timer("source loading");
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }();
    const char* stage = "lexing";
    try {
        const auto tokens = [&]() {
            StageTimer timer("lexing");
            return frontend::lex(source);
        }();

        stage = "parsing";
        auto parsed = [&]() {
            StageTimer timer("parsing");
            return intermediate::parse_cinnabar(tokens);
        }();

        core::render_diagnostics(source, source_filename, parsed.diagnostics, std::cerr);
        if (parsed.diagnostics.has_errors()) {
            return 1;
        }

        stage = "semantic analysis";
        intermediate::AnalysisResult analysis = [&]() {
            StageTimer timer("semantic analysis");
            return intermediate::analyze(parsed.ast, tokens);
        }();
        core::render_diagnostics(source, source_filename, analysis.diagnostics, std::cerr);
        if (analysis.diagnostics.has_errors()) {
            return 1;
        }

        stage = "code generation";
        auto compilation = [&]() {
            StageTimer timer("code generation and linking");
            return backend::compile(parsed.ast, analysis.program, tokens, output_path);
        }();

        if (!compilation) {
            std::cerr << "error: " << compilation.error().message() << '\n';
            return 1;
        }

        std::cout << "Wrote " << path_to_utf8(output_path) << '\n';
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "error: compiler failure during " << stage << ": " << exception.what() << '\n';
        return 1;
    }
}
