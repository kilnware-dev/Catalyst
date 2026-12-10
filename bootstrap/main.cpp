#include "backend/llvm/backend.hpp"
#include "frontend/lexer.hpp"
#include "frontend/source_file.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/semantic.hpp"

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <io.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace {
    bool timing_enabled = true;

    std::string path_to_utf8(const std::filesystem::path& path) {
        const std::u8string utf8 = path.u8string();
        return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    }

    class StageTimer {
      public:
        explicit StageTimer(std::string_view name) : name(name), start(std::chrono::steady_clock::now()) {}

        ~StageTimer() {
            if (!timing_enabled) {
                return;
            }
            const double elapsed =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            std::cerr << "[timing] " << name << ": " << std::fixed << std::setprecision(2) << elapsed << " ms\n";
        }

      private:
        std::string_view name;
        std::chrono::steady_clock::time_point start;
    };

    void report_timing(std::string_view name, std::optional<double> milliseconds, std::string_view fallback) {
        if (!timing_enabled) {
            return;
        }
        std::cerr << "[timing] " << name << ": ";
        if (milliseconds) {
            std::cerr << std::fixed << std::setprecision(2) << *milliseconds << " ms\n";
        } else {
            std::cerr << fallback << '\n';
        }
    }

    void report_compilation_timings(const backend::CompilationTimings& timings, bool bitcode_output) {
        report_timing("LLVM initialization", timings.llvm_initialization_ms, "not reached");
        report_timing("LLVM IR generation", timings.llvm_ir_generation_ms, "not reached");
        report_timing("LLVM module verification", timings.llvm_module_verification_ms, "not reached");
        report_timing("LLVM bitcode round trip", timings.llvm_bitcode_round_trip_ms, "not reached");
        report_timing("Bitcode file emission", timings.bitcode_file_emission_ms,
                      bitcode_output ? "not reached" : "not applicable");
        report_timing("LLVM optimization passes", timings.llvm_optimization_passes_ms,
                      "not configured (no LLVM IR optimization pipeline)");
        report_timing("LLVM machine-code pipeline setup", timings.llvm_codegen_pipeline_setup_ms,
                      bitcode_output ? "not applicable for bitcode output" : "not reached");
        report_timing("LLVM machine code generation", timings.llvm_machine_code_generation_ms,
                      bitcode_output ? "not applicable for bitcode output" : "not reached");
        if (timing_enabled && timings.llvm_machine_code_generation_ms && timings.llvm_defined_function_count != 0) {
            const double average =
                *timings.llvm_machine_code_generation_ms / static_cast<double>(timings.llvm_defined_function_count);
            std::cerr << "[timing] LLVM machine code generation average per defined function: " << std::fixed
                      << std::setprecision(2) << average << " ms across " << timings.llvm_defined_function_count
                      << " functions (module-level overhead included)\n";
        }
        report_timing("Object file emission", timings.object_file_emission_ms,
                      bitcode_output ? "not applicable for bitcode output" : "not reached");
        const std::string_view linker_startup_fallback =
            !timings.linking_requested
                ? "not applicable"
                : (timings.linker_runs_in_process ? "not applicable (LLD runs in-process)" : "not reached");
        report_timing("Linker process startup", timings.linker_process_startup_ms, linker_startup_fallback);
        report_timing("Linking itself", timings.linking_ms, timings.linking_requested ? "not reached" : "not applicable");
    }

    std::string ascii_argument(int index, int argc, char** argv) {
        if (index >= argc) {
            return {};
        }
        return argv[index];
    }

#if defined(_WIN32)
    std::string ascii_argument(int index, int argc, wchar_t** argv) {
        if (index >= argc) {
            return {};
        }
        std::string result;
        for (const wchar_t character : std::wstring_view(argv[index])) {
            if (character < 0 || character > 0x7f) {
                return {};
            }
            result.push_back(static_cast<char>(character));
        }
        return result;
    }
#endif

    usize terminal_width() {
#if defined(_WIN32)
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (GetConsoleScreenBufferInfo(GetStdHandle(STD_ERROR_HANDLE), &info)) {
            return static_cast<usize>(info.srWindow.Right - info.srWindow.Left + 1);
        }
#else
        winsize size{};
        if (ioctl(STDERR_FILENO, TIOCGWINSZ, &size) == 0) {
            return size.ws_col;
        }
#endif
        if (const char* columns = std::getenv("COLUMNS")) {
            const std::string_view value(columns);
            usize parsed = 0;
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (error == std::errc{} && end == value.data() + value.size() && parsed > 0 && parsed <= 10000) {
                return parsed;
            }
        }
        return 0;
    }

    bool stderr_is_terminal() {
#if defined(_WIN32)
        return _isatty(_fileno(stderr)) != 0;
#else
        return isatty(STDERR_FILENO) != 0;
#endif
    }

    std::vector<core::SyntaxHighlight> syntax_highlights(const frontend::TokenBuffer& tokens,
                                                         core::SourceFileId source_file) {
        std::vector<core::SyntaxHighlight> highlights;
        for (const frontend::Token& token : tokens) {
            std::optional<core::SyntaxHighlightStyle> style;
            if (token.kind == frontend::Token::Kind::number_literal || token.kind == frontend::Token::Kind::string_literal ||
                token.kind == frontend::Token::Kind::character_literal || token.kind == frontend::Token::Kind::kw_true ||
                token.kind == frontend::Token::Kind::kw_false || token.kind == frontend::Token::Kind::kw_nullptr) {
                style = core::SyntaxHighlightStyle::literal;
            } else if (token.kind >= frontend::Token::Kind::kw_alignas && token.kind <= frontend::Token::Kind::kw_while) {
                style = core::SyntaxHighlightStyle::keyword;
                switch (token.kind) {
                case frontend::Token::Kind::kw_bool:
                case frontend::Token::Kind::kw_char:
                case frontend::Token::Kind::kw_f32:
                case frontend::Token::Kind::kw_f64:
                case frontend::Token::Kind::kw_float:
                case frontend::Token::Kind::kw_i08:
                case frontend::Token::Kind::kw_i16:
                case frontend::Token::Kind::kw_i32:
                case frontend::Token::Kind::kw_i64:
                case frontend::Token::Kind::kw_i128:
                case frontend::Token::Kind::kw_u08:
                case frontend::Token::Kind::kw_u16:
                case frontend::Token::Kind::kw_u32:
                case frontend::Token::Kind::kw_u64:
                case frontend::Token::Kind::kw_u128:
                case frontend::Token::Kind::kw_usize:
                case frontend::Token::Kind::kw_void:
                case frontend::Token::Kind::kw_wchar:
                case frontend::Token::Kind::kw_wwchar:
                    style = core::SyntaxHighlightStyle::type_name;
                    break;
                default:
                    break;
                }
            } else if (token.kind == frontend::Token::Kind::identifier) {
                style = core::SyntaxHighlightStyle::identifier;
            }
            if (style) {
                highlights.push_back(
                    core::SyntaxHighlight{core::SourceSpan{token.offset, token.length, source_file}, *style});
            }
        }
        return highlights;
    }

    std::optional<core::DiagnosticFormat> diagnostic_format(std::string_view name) {
        if (name == "rich") {
            return core::DiagnosticFormat::rich;
        }
        if (name == "compact") {
            return core::DiagnosticFormat::compact;
        }
        if (name == "plain") {
            return core::DiagnosticFormat::plain;
        }
        if (name == "json") {
            return core::DiagnosticFormat::json;
        }
        return std::nullopt;
    }
} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
#else
int main(int argc, char** argv) {
#endif
    std::filesystem::path input_path;
    std::filesystem::path output_path;
    bool has_output_path = false;
    bool use_unicode = true;
    std::optional<bool> color_override;
    std::optional<bool> hyperlink_override;
    core::DiagnosticOptions diagnostic_options;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = ascii_argument(index, argc, argv);
        if (argument == "-o") {
            if (index + 1 >= argc) {
                std::cerr << "Expected an output path after -o\n";
                return 2;
            }
            output_path = argv[++index];
            has_output_path = true;
        } else if (argument.starts_with("--diagnostics=")) {
            const auto format = diagnostic_format(std::string_view(argument).substr(14));
            if (!format) {
                std::cerr << "Expected rich, compact, plain, or json after --diagnostics=\n";
                return 2;
            }
            diagnostic_options.format = *format;
            if (*format == core::DiagnosticFormat::plain) {
                use_unicode = false;
                color_override = false;
            }
        } else if (argument == "--diagnostics-color=always") {
            color_override = true;
        } else if (argument == "--diagnostics-color=never") {
            color_override = false;
        } else if (argument == "--diagnostics-hyperlinks=always") {
            hyperlink_override = true;
        } else if (argument == "--diagnostics-hyperlinks=never") {
            hyperlink_override = false;
        } else if (argument == "--diagnostics-ascii") {
            use_unicode = false;
        } else if (argument.starts_with("--diagnostics-width=")) {
            const std::string_view value = std::string_view(argument).substr(20);
            usize parsed = 0;
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (error != std::errc{} || end != value.data() + value.size() || parsed == 0 || parsed > 10000) {
                std::cerr << "Expected a positive column count after --diagnostics-width=\n";
                return 2;
            }
            diagnostic_options.terminal_width = parsed;
        } else if (!argument.empty() && argument.front() == '-') {
            std::cerr << "Unknown option: " << argument << '\n';
            return 2;
        } else if (input_path.empty()) {
            input_path = argv[index];
        } else {
            std::cerr << "Unexpected positional argument\n";
            return 2;
        }
    }
    if (input_path.empty()) {
        std::cerr << "Usage: Catalyst <source.cb> [-o <output>] [--diagnostics=rich|compact|plain|json]\n";
        return 2;
    }

    diagnostic_options.unicode = use_unicode;
    const bool terminal = stderr_is_terminal();
    const char* terminal_kind = std::getenv("TERM");
    diagnostic_options.color = color_override.value_or(terminal && std::getenv("NO_COLOR") == nullptr &&
                                                       (!terminal_kind || std::string_view(terminal_kind) != "dumb"));
    if (diagnostic_options.color) {
#if defined(_WIN32)
        diagnostic_options.color_depth = core::DiagnosticColorDepth::truecolor;
#else
        const char* color_term = std::getenv("COLORTERM");
        const char* term = std::getenv("TERM");
        if (color_term && (std::string_view(color_term) == "truecolor" || std::string_view(color_term) == "24bit")) {
            diagnostic_options.color_depth = core::DiagnosticColorDepth::truecolor;
        } else if (term && std::string_view(term).find("256color") != std::string_view::npos) {
            diagnostic_options.color_depth = core::DiagnosticColorDepth::ansi256;
        } else {
            diagnostic_options.color_depth = core::DiagnosticColorDepth::ansi16;
        }
#endif
    }
    const char* terminal_emulator = std::getenv("WT_SESSION");
    const char* vte_version = std::getenv("VTE_VERSION");
    diagnostic_options.hyperlinks = hyperlink_override.value_or(terminal && (terminal_emulator || vte_version));
    if (diagnostic_options.terminal_width == 0) {
        diagnostic_options.terminal_width = terminal_width();
    }
#if defined(_WIN32)
    if ((diagnostic_options.color || diagnostic_options.hyperlinks) && terminal) {
        const HANDLE stderr_handle = GetStdHandle(STD_ERROR_HANDLE);
        DWORD mode = 0;
        if (!GetConsoleMode(stderr_handle, &mode) ||
            !SetConsoleMode(stderr_handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
            diagnostic_options.color = false;
            diagnostic_options.hyperlinks = false;
        }
    }
#endif
    timing_enabled = diagnostic_options.format != core::DiagnosticFormat::json;
    std::string source_filename = path_to_utf8(std::filesystem::absolute(input_path));
    core::Diagnostics json_diagnostics;
    const bool json_mode = diagnostic_options.format == core::DiagnosticFormat::json;
    const auto collect_json_diagnostics = [&](core::Diagnostics& diagnostics) {
        json_diagnostics.errors.insert(json_diagnostics.errors.end(), std::make_move_iterator(diagnostics.errors.begin()),
                                       std::make_move_iterator(diagnostics.errors.end()));
        json_diagnostics.warnings.insert(json_diagnostics.warnings.end(),
                                         std::make_move_iterator(diagnostics.warnings.begin()),
                                         std::make_move_iterator(diagnostics.warnings.end()));
    };

    if (!has_output_path) {
        output_path = input_path;
#if defined(_WIN32)
        output_path.replace_extension(".exe");
#else
        output_path.replace_extension();
#endif
    }

    std::ifstream input = std::ifstream(input_path, std::ios::binary);
    if (!input) {
        const std::string message = "Could not open source file: " + path_to_utf8(input_path);
        if (json_mode) {
            diagnostic_options.failure_message = message;
            core::render_diagnostics({}, source_filename, json_diagnostics, std::cout, diagnostic_options);
        } else {
            std::cerr << message << '\n';
        }
        return 1;
    }

    StageTimer total_timer("total");
    std::string source = [&]() {
        StageTimer timer("source loading");
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }();
    frontend::SourceFileTable source_files;
    core::SourceFileId source_file_id;
    const char* stage = "lexing";
    backend::CompilationTimings compilation_timings;
    bool compilation_timing_reported = false;
    bool bitcode_output = false;
    try {
        source_file_id = [&]() {
            StageTimer timer("lexing");
            return source_files.add(input_path, source);
        }();
        frontend::SourceFile& source_file = source_files.get(source_file_id);
        source_filename = path_to_utf8(source_file.canonical_path);
        const std::string& source = source_file.contents;
        frontend::TokenBuffer& tokens = source_file.tokens;
        source_file.highlights = syntax_highlights(tokens, source_file_id);
        const std::vector<core::SyntaxHighlight>& highlights = source_file.highlights;
        std::ostream& diagnostic_stream = diagnostic_options.format == core::DiagnosticFormat::json ? std::cout : std::cerr;

        stage = "parsing";
        auto parsed = [&]() {
            StageTimer timer("parsing");
            return intermediate::parse_cinnabar(tokens, source_file_id);
        }();
        const bool parse_errors = parsed.diagnostics.has_errors();
        if (json_mode) {
            collect_json_diagnostics(parsed.diagnostics);
        } else if (parsed.diagnostics.has_errors() || parsed.diagnostics.has_warnings()) {
            core::render_diagnostics(source, source_filename, parsed.diagnostics, diagnostic_stream, diagnostic_options,
                                     highlights);
        }
        if (parse_errors) {
            if (json_mode) {
                core::render_diagnostics(source, source_filename, json_diagnostics, diagnostic_stream, diagnostic_options,
                                         highlights);
            }
            return 1;
        }

        stage = "semantic analysis";
        intermediate::AnalysisResult analysis = [&]() {
            StageTimer timer("semantic analysis");
            return intermediate::analyze(parsed.ast, tokens);
        }();
        const bool semantic_errors = analysis.diagnostics.has_errors();
        if (json_mode) {
            collect_json_diagnostics(analysis.diagnostics);
        } else if (analysis.diagnostics.has_errors() || analysis.diagnostics.has_warnings()) {
            core::render_diagnostics(source, source_filename, analysis.diagnostics, diagnostic_stream, diagnostic_options,
                                     highlights);
        }
        if (semantic_errors) {
            if (json_mode) {
                core::render_diagnostics(source, source_filename, json_diagnostics, diagnostic_stream, diagnostic_options,
                                         highlights);
            }
            return 1;
        }

        stage = "code generation";
        bitcode_output = output_path.extension() == ".bc";
        auto compilation = [&]() {
            StageTimer timer("backend total");
            return backend::compile(parsed.ast, analysis.program, tokens, output_path, compilation_timings);
        }();
        report_compilation_timings(compilation_timings, bitcode_output);
        compilation_timing_reported = true;

        if (!compilation) {
            if (json_mode) {
                diagnostic_options.failure_message = compilation.error().message();
                core::render_diagnostics(source, source_filename, json_diagnostics, diagnostic_stream, diagnostic_options,
                                         highlights);
            } else {
                std::cerr << "error: " << compilation.error().message() << '\n';
            }
            return 1;
        }

        if (json_mode) {
            core::render_diagnostics(source, source_filename, json_diagnostics, std::cout, diagnostic_options, highlights);
        } else {
            std::cout << "Wrote " << path_to_utf8(output_path) << '\n';
        }
        return 0;
    } catch (const std::exception& exception) {
        if (stage == std::string_view("code generation") && !compilation_timing_reported) {
            report_compilation_timings(compilation_timings, bitcode_output);
        }
        if (json_mode) {
            const std::string failure = "compiler failure during " + std::string(stage) + ": " + exception.what();
            diagnostic_options.failure_message = failure;
            core::render_diagnostics(source, source_filename, json_diagnostics, std::cout, diagnostic_options);
        } else {
            std::cerr << "error: compiler failure during " << stage << ": " << exception.what() << '\n';
        }
        return 1;
    }
}
