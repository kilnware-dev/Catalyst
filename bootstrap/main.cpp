#include "backend/llvm/backend.hpp"
#include "frontend/lexer.hpp"
#include "frontend/source_file.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/semantic.hpp"
#include "intermediate/source_graph.hpp"

#include <CLI/CLI.hpp>

#include <charconv>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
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
    struct TimingPolicy {
        bool enabled = true;
    };

    std::string path_to_utf8(const std::filesystem::path& path) {
        const std::u8string utf8 = path.u8string();
        return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    }

    class StageTimer {
      public:
        StageTimer(TimingPolicy timing, std::string_view name)
            : name(name), start(std::chrono::steady_clock::now()), enabled(timing.enabled) {}

        ~StageTimer() {
            if (!enabled) {
                return;
            }
            const double elapsed =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            std::cerr << "[timing] " << name << ": " << std::fixed << std::setprecision(2) << elapsed << " ms\n";
        }

      private:
        std::string_view name;
        std::chrono::steady_clock::time_point start;
        bool enabled;
    };

    void report_timing(TimingPolicy timing, std::string_view name, std::optional<double> milliseconds,
                       std::string_view fallback) {
        if (!timing.enabled) {
            return;
        }
        std::cerr << "[timing] " << name << ": ";
        if (milliseconds) {
            std::cerr << std::fixed << std::setprecision(2) << *milliseconds << " ms\n";
        } else {
            std::cerr << fallback << '\n';
        }
    }

    void report_compilation_timings(const backend::CompilationTimings& timings, bool bitcode_output,
                                    TimingPolicy timing) {
        report_timing(timing, "LLVM initialization", timings.llvm_initialization_ms, "not reached");
        report_timing(timing, "LLVM IR generation", timings.llvm_ir_generation_ms, "not reached");
        report_timing(timing, "LLVM module verification", timings.llvm_module_verification_ms, "not reached");
        report_timing(timing, "LLVM bitcode round trip", timings.llvm_bitcode_round_trip_ms, "not reached");
        report_timing(timing, "Bitcode file emission", timings.bitcode_file_emission_ms,
                      bitcode_output ? "not reached" : "not applicable");
        report_timing(timing, "LLVM optimization passes", timings.llvm_optimization_passes_ms,
                      "not configured (no LLVM IR optimization pipeline)");
        report_timing(timing, "LLVM machine-code pipeline setup", timings.llvm_codegen_pipeline_setup_ms,
                      bitcode_output ? "not applicable for bitcode output" : "not reached");
        report_timing(timing, "LLVM machine code generation", timings.llvm_machine_code_generation_ms,
                      bitcode_output ? "not applicable for bitcode output" : "not reached");
        if (timing.enabled && timings.llvm_machine_code_generation_ms && timings.llvm_defined_function_count != 0) {
            const double average =
                *timings.llvm_machine_code_generation_ms / static_cast<double>(timings.llvm_defined_function_count);
            std::cerr << "[timing] LLVM machine code generation average per defined function: " << std::fixed
                      << std::setprecision(2) << average << " ms across " << timings.llvm_defined_function_count
                      << " functions (module-level overhead included)\n";
        }
        report_timing(timing, "Object file emission", timings.object_file_emission_ms,
                      bitcode_output ? "not applicable for bitcode output" : "not reached");
        const std::string_view linker_startup_fallback =
            !timings.linking_requested
                ? "not applicable"
                : (timings.linker_runs_in_process ? "not applicable (LLD runs in-process)" : "not reached");
        report_timing(timing, "Linker process startup", timings.linker_process_startup_ms, linker_startup_fallback);
        report_timing(timing, "Linking itself", timings.linking_ms,
                      timings.linking_requested ? "not reached" : "not applicable");
    }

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

    enum class CompilationStage { source_loading, lexing, parsing, semantic_analysis, code_generation };

    std::string_view stage_name(CompilationStage stage) {
        switch (stage) {
        case CompilationStage::source_loading:
            return "source loading";
        case CompilationStage::lexing:
            return "lexing";
        case CompilationStage::parsing:
            return "parsing";
        case CompilationStage::semantic_analysis:
            return "semantic analysis";
        case CompilationStage::code_generation:
            return "code generation";
        }
        return "compilation";
    }

    enum class CompilationFailureKind { backend, exception };

    struct CompilationFailure {
        CompilationFailureKind kind;
        CompilationStage stage;
        std::string message;
    };

    enum class CompilationOutcomeState { before_source_diagnostics, source_diagnostics, semantic_diagnostics, backend };

    enum class ArtifactKind { executable, bitcode };

    struct CompilationStorage {
        StringInterner interner;
        frontend::SourceFileTable source_files;

        CompilationStorage() : source_files(interner) {}
    };

    struct CompilationRequest {
        std::filesystem::path input_path;
        std::filesystem::path output_path;
        std::vector<std::filesystem::path> source_paths;
        std::ifstream input;
        TimingPolicy timing;

        CompilationRequest(std::filesystem::path input_path, std::filesystem::path output_path,
                           std::vector<std::filesystem::path> source_paths, std::ifstream input, TimingPolicy timing)
            : input_path(std::move(input_path)), output_path(std::move(output_path)),
              source_paths(std::move(source_paths)), input(std::move(input)), timing(timing) {}
    };

    struct CompilationOutcome {
        CompilationOutcome() : storage(std::make_unique<CompilationStorage>()) {}
        CompilationOutcome(const CompilationOutcome&) = delete;
        CompilationOutcome& operator=(const CompilationOutcome&) = delete;
        CompilationOutcome(CompilationOutcome&&) = default;
        CompilationOutcome& operator=(CompilationOutcome&&) = default;

        std::unique_ptr<CompilationStorage> storage;
        std::filesystem::path output_path;
        ArtifactKind artifact_kind = ArtifactKind::executable;
        core::SourceFileId entry_source;
        std::string source_filename;
        core::Diagnostics source_diagnostics;
        core::Diagnostics semantic_diagnostics;
        CompilationOutcomeState state = CompilationOutcomeState::before_source_diagnostics;
        std::optional<CompilationFailure> failure;
        backend::CompilationTimings backend_timings;

        bool source_diagnostics_ready() const noexcept {
            return state != CompilationOutcomeState::before_source_diagnostics;
        }
        bool semantic_diagnostics_ready() const noexcept {
            return state == CompilationOutcomeState::semantic_diagnostics || state == CompilationOutcomeState::backend;
        }
        bool backend_was_attempted() const noexcept { return state == CompilationOutcomeState::backend; }
        bool succeeded() const noexcept { return backend_was_attempted() && !failure; }
    };

    CompilationOutcome compile_source(CompilationRequest request) {
        CompilationOutcome outcome;
        outcome.output_path = request.output_path;
        outcome.artifact_kind = request.output_path.extension() == ".bc" ? ArtifactKind::bitcode
                                                                           : ArtifactKind::executable;
        CompilationStage stage = CompilationStage::source_loading;

        try {
            std::string source = [&]() {
                StageTimer timer(request.timing, "source loading");
                return std::string(std::istreambuf_iterator<char>(request.input), std::istreambuf_iterator<char>());
            }();
            frontend::SourceFileTable& source_files = outcome.storage->source_files;

            stage = CompilationStage::lexing;
            outcome.entry_source = [&]() {
                StageTimer timer(request.timing, "lexing");
                return source_files.add(request.input_path, std::move(source));
            }();
            outcome.source_filename = path_to_utf8(source_files.get(outcome.entry_source).canonical_path);
            source_files.get(outcome.entry_source).highlights =
                syntax_highlights(source_files.get(outcome.entry_source).tokens, outcome.entry_source);

            intermediate::CinnabarAST ast;
            stage = CompilationStage::parsing;
            intermediate::SourceGraph source_graph = [&]() {
                intermediate::SourceGraphBuilder source_graph_builder(source_files, ast, outcome.source_diagnostics,
                                                                       std::move(request.source_paths));
                StageTimer timer(request.timing, "source registration and parsing");
                return source_graph_builder.build(request.input_path);
            }();
            for (frontend::SourceFile& file : source_files.all()) {
                if (file.highlights.empty()) {
                    file.highlights = syntax_highlights(file.tokens, file.id);
                }
            }
            frontend::SourceFile& entry_file = source_files.get(outcome.entry_source);
            frontend::TokenBuffer& tokens = entry_file.tokens;
            outcome.state = CompilationOutcomeState::source_diagnostics;
            if (outcome.source_diagnostics.has_errors()) {
                return outcome;
            }

            stage = CompilationStage::semantic_analysis;
            intermediate::AnalysisResult analysis = [&]() {
                StageTimer timer(request.timing, "semantic analysis");
                return intermediate::analyze(ast, tokens, &source_graph.function_visibility());
            }();
            outcome.semantic_diagnostics = std::move(analysis.diagnostics);
            const auto add_unsupported = [&](core::SourceSpan span, std::string message) {
                outcome.semantic_diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                                 std::move(message));
            };
            for (const intermediate::RegisteredLibrary& library : source_graph.libraries()) {
                add_unsupported(library.span, "Library registration is parsed but library resolution is not implemented");
            }
            if (source_graph.registered_sources().size() > 1) {
                for (const intermediate::Expr::ID declaration : ast.top_level_declarations) {
                    const intermediate::Expr::ID visible_declaration =
                        ast.is<intermediate::ExportDecl>(declaration)
                            ? ast.get<intermediate::ExportDecl>(declaration).declaration
                            : declaration;
                    if (ast.is<intermediate::ClassDecl>(visible_declaration)) {
                        // Exported class templates use the same class visibility graph as
                        // ordinary classes; their type arguments are resolved by semantic analysis.
                    } else if (ast.is<intermediate::TypeAliasDecl>(visible_declaration)) {
                        // Alias templates are declarations too; import visibility is handled
                        // by the declaration's exported name just like other type aliases.
                    } else if (ast.is<intermediate::ConceptDecl>(visible_declaration) ||
                               ast.is<intermediate::OperatorDecl>(visible_declaration) ||
                               ast.is<intermediate::VariableDecl>(visible_declaration) ||
                               ast.is<intermediate::VariableDeclGroup>(visible_declaration)) {
                        add_unsupported(visible_declaration.span,
                                        "Cross-file visibility currently supports only free function declarations");
                    } else if (ast.is<intermediate::FunctionDecl>(visible_declaration)) {
                        const intermediate::FunctionDecl& function = ast.get<intermediate::FunctionDecl>(visible_declaration);
                        if (!function.template_parameters.empty() || function.constraint) {
                            add_unsupported(function.name_span,
                                            "Cross-file function-template visibility is not implemented");
                        }
                    }
                }
            }
            outcome.state = CompilationOutcomeState::semantic_diagnostics;
            if (outcome.semantic_diagnostics.has_errors()) {
                return outcome;
            }

            stage = CompilationStage::code_generation;
            const bool bitcode_output = outcome.artifact_kind == ArtifactKind::bitcode;
            outcome.state = CompilationOutcomeState::backend;
            auto compilation = [&]() {
                StageTimer timer(request.timing, "backend total");
                return backend::compile(ast, analysis.program, tokens, outcome.output_path, outcome.backend_timings);
            }();
            if (!compilation) {
                outcome.failure = CompilationFailure{CompilationFailureKind::backend, stage,
                                                     compilation.error().message()};
                return outcome;
            }
        } catch (const std::exception& exception) {
            outcome.failure = CompilationFailure{CompilationFailureKind::exception, stage, exception.what()};
        }

        return outcome;
    }
} // namespace

template <typename CharT>
int run_compiler(int argc, CharT** argv) {
    std::string input_argument;
    std::string output_argument;
    std::vector<std::string> source_path_arguments;
    std::vector<std::filesystem::path> source_paths;
    std::filesystem::path input_path;
    std::filesystem::path output_path;
    bool has_output_path = false;
    bool use_unicode = true;
    bool diagnostics_ascii = false;
    std::string diagnostics_name = "rich";
    std::string color_name = "auto";
    std::string hyperlinks_name = "auto";
    usize requested_width = 0;
    std::optional<bool> color_override;
    std::optional<bool> hyperlink_override;
    core::DiagnosticOptions diagnostic_options;
    CLI::App app{"Catalyst compiler for Cinnabar"};
    app.set_help_flag("-h,--help", "Print this help message and exit");
    app.add_option("source", input_argument, "Cinnabar source file")->required();
    app.add_option("-o,--output", output_argument, "Output artifact path");
    app.add_option("-I,--source-path", source_path_arguments,
                   "Add a directory searched by quoted include and import paths");
    app.add_option("--diagnostics", diagnostics_name, "Diagnostic format")
        ->check(CLI::IsMember(std::vector<std::string>{"rich", "compact", "plain", "json"}))
        ->default_val("rich");
    app.add_option("--diagnostics-color", color_name, "Diagnostic color: auto, always, or never")
        ->check(CLI::IsMember(std::vector<std::string>{"auto", "always", "never"}))
        ->default_val("auto");
    app.add_option("--diagnostics-hyperlinks", hyperlinks_name, "Diagnostic hyperlinks: auto, always, or never")
        ->check(CLI::IsMember(std::vector<std::string>{"auto", "always", "never"}))
        ->default_val("auto");
    app.add_flag("--diagnostics-ascii", diagnostics_ascii, "Use ASCII diagnostic symbols");
    app.add_option("--diagnostics-width", requested_width, "Diagnostic rendering width in columns")
        ->check(CLI::Range(1, 10000));
    app.footer("Color and hyperlinks default to automatic terminal detection.");
    try {
        app.parse(argc, argv);
    } catch (const CLI::ParseError& error) {
        return app.exit(error);
    }

    input_path = std::filesystem::u8path(input_argument);
    source_paths.reserve(source_path_arguments.size());
    for (const std::string& path : source_path_arguments) {
        std::filesystem::path resolved = std::filesystem::u8path(path);
        if (resolved.is_relative()) {
            resolved = std::filesystem::absolute(resolved);
        }
        source_paths.push_back(std::move(resolved));
    }
    if (!output_argument.empty()) {
        output_path = std::filesystem::u8path(output_argument);
        has_output_path = true;
    }
    diagnostic_options.format = *diagnostic_format(diagnostics_name);
    if (diagnostics_name == "plain") {
        use_unicode = false;
        color_override = false;
    }
    if (diagnostics_ascii) {
        use_unicode = false;
    }
    if (color_name == "always") {
        color_override = true;
    } else if (color_name == "never") {
        color_override = false;
    }
    if (hyperlinks_name == "always") {
        hyperlink_override = true;
    } else if (hyperlinks_name == "never") {
        hyperlink_override = false;
    }
    diagnostic_options.terminal_width = requested_width;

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
    std::string source_filename = path_to_utf8(std::filesystem::absolute(input_path));
    core::Diagnostics json_diagnostics;
    const bool json_mode = diagnostic_options.format == core::DiagnosticFormat::json;
    const TimingPolicy timing{!json_mode};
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

    StageTimer total_timer(timing, "total");
    CompilationRequest request(input_path, output_path, std::move(source_paths), std::move(input), timing);
    CompilationOutcome outcome = compile_source(std::move(request));
    if (!outcome.source_filename.empty()) {
        source_filename = std::move(outcome.source_filename);
    }
    std::ostream& diagnostic_stream = json_mode ? std::cout : std::cerr;

    const auto render_failure = [&](const CompilationFailure& failure) {
        const std::string message = failure.kind == CompilationFailureKind::backend
                                        ? failure.message
                                        : "compiler failure during " + std::string(stage_name(failure.stage)) + ": " +
                                              failure.message;
        if (json_mode) {
            diagnostic_options.failure_message = message;
            frontend::render_source_diagnostics(outcome.storage->source_files, json_diagnostics, std::cout,
                                                diagnostic_options);
        } else {
            std::cerr << "error: " << message << '\n';
        }
    };

    if (outcome.failure && !outcome.source_diagnostics_ready()) {
        if (outcome.backend_was_attempted()) {
            report_compilation_timings(outcome.backend_timings, outcome.artifact_kind == ArtifactKind::bitcode, timing);
        }
        render_failure(*outcome.failure);
        return 1;
    }

    if (outcome.source_diagnostics_ready()) {
        if (json_mode) {
            collect_json_diagnostics(outcome.source_diagnostics);
        } else if (outcome.source_diagnostics.has_errors() || outcome.source_diagnostics.has_warnings()) {
            frontend::render_source_diagnostics(outcome.storage->source_files, outcome.source_diagnostics,
                                                diagnostic_stream, diagnostic_options);
        }
    }
    if (outcome.source_diagnostics.has_errors()) {
        if (json_mode) {
            frontend::render_source_diagnostics(outcome.storage->source_files, json_diagnostics, diagnostic_stream,
                                                diagnostic_options);
        }
        return 1;
    }

    if (outcome.failure && !outcome.semantic_diagnostics_ready()) {
        render_failure(*outcome.failure);
        return 1;
    }

    if (outcome.semantic_diagnostics_ready()) {
        if (json_mode) {
            collect_json_diagnostics(outcome.semantic_diagnostics);
        } else if (outcome.semantic_diagnostics.has_errors() || outcome.semantic_diagnostics.has_warnings()) {
            frontend::render_source_diagnostics(outcome.storage->source_files, outcome.semantic_diagnostics,
                                                diagnostic_stream, diagnostic_options);
        }
    }
    if (outcome.semantic_diagnostics.has_errors()) {
        if (json_mode) {
            frontend::render_source_diagnostics(outcome.storage->source_files, json_diagnostics, diagnostic_stream,
                                                diagnostic_options);
        }
        return 1;
    }

    if (outcome.backend_was_attempted()) {
        report_compilation_timings(outcome.backend_timings, outcome.artifact_kind == ArtifactKind::bitcode, timing);
    }
    if (outcome.failure) {
        render_failure(*outcome.failure);
        return 1;
    }
    if (!outcome.succeeded()) {
        render_failure({CompilationFailureKind::exception, CompilationStage::code_generation,
                        "compilation ended before producing an artifact"});
        return 1;
    }
    if (json_mode) {
        frontend::render_source_diagnostics(outcome.storage->source_files, json_diagnostics, std::cout,
                                            diagnostic_options);
    } else {
        std::cout << "Wrote " << path_to_utf8(outcome.output_path) << '\n';
    }
    return 0;
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    return run_compiler(argc, argv);
}
#else
int main(int argc, char** argv) { return run_compiler(argc, argv); }
#endif
