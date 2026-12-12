#include "backend/llvm/backend.hpp"
#include "driver/compilation_reporter.hpp"
#include "frontend/lexer.hpp"
#include "frontend/source_file.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/semantic.hpp"
#include "intermediate/source_graph.hpp"

#include <CLI/CLI.hpp>

#include <chrono>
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
#endif

namespace {
    class StageTimer {
      public:
        StageTimer(driver::TimingPolicy timing, std::ostream& output, std::string_view name)
            : name(name), start(std::chrono::steady_clock::now()), enabled(timing.enabled), output(output) {}

        ~StageTimer() {
            if (!enabled) {
                return;
            }
            const double elapsed =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            output << "[timing] " << name << ": " << std::fixed << std::setprecision(2) << elapsed << " ms\n";
        }

      private:
        std::string_view name;
        std::chrono::steady_clock::time_point start;
        bool enabled;
        std::ostream& output;
    };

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

    struct CompilationRequest {
        std::filesystem::path input_path;
        std::filesystem::path output_path;
        std::vector<std::filesystem::path> source_paths;
        std::ifstream input;
        driver::TimingPolicy timing;

        CompilationRequest(std::filesystem::path input_path, std::filesystem::path output_path,
                           std::vector<std::filesystem::path> source_paths, std::ifstream input,
                           driver::TimingPolicy timing)
            : input_path(std::move(input_path)), output_path(std::move(output_path)),
              source_paths(std::move(source_paths)), input(std::move(input)), timing(timing) {}
    };

    driver::CompilationOutcome compile_source(CompilationRequest request) {
        driver::CompilationOutcome outcome;
        outcome.output_path = request.output_path;
        outcome.artifact_kind = request.output_path.extension() == ".bc" ? driver::ArtifactKind::bitcode
                                                                           : driver::ArtifactKind::executable;
        driver::CompilationStage stage = driver::CompilationStage::source_loading;

        try {
            std::string source = [&]() {
                StageTimer timer(request.timing, std::cerr, "source loading");
                return std::string(std::istreambuf_iterator<char>(request.input), std::istreambuf_iterator<char>());
            }();
            frontend::SourceFileTable& source_files = outcome.storage->source_files;

            stage = driver::CompilationStage::lexing;
            outcome.entry_source = [&]() {
                StageTimer timer(request.timing, std::cerr, "lexing");
                return source_files.add(request.input_path, std::move(source));
            }();
            outcome.source_filename = frontend::source_path_to_utf8(source_files.get(outcome.entry_source).canonical_path);
            source_files.get(outcome.entry_source).highlights =
                syntax_highlights(source_files.get(outcome.entry_source).tokens, outcome.entry_source);

            intermediate::CinnabarAST ast;
            stage = driver::CompilationStage::parsing;
            intermediate::SourceGraph source_graph = [&]() {
                intermediate::SourceGraphBuilder source_graph_builder(source_files, ast, outcome.source_diagnostics,
                                                                       std::move(request.source_paths));
                StageTimer timer(request.timing, std::cerr, "source registration and parsing");
                return source_graph_builder.build(request.input_path);
            }();
            for (frontend::SourceFile& file : source_files.all()) {
                if (file.highlights.empty()) {
                    file.highlights = syntax_highlights(file.tokens, file.id);
                }
            }
            frontend::SourceFile& entry_file = source_files.get(outcome.entry_source);
            frontend::TokenBuffer& tokens = entry_file.tokens;
            outcome.state = driver::CompilationOutcomeState::source_diagnostics;
            if (outcome.source_diagnostics.has_errors()) {
                return outcome;
            }

            stage = driver::CompilationStage::semantic_analysis;
            intermediate::AnalysisResult analysis = [&]() {
                StageTimer timer(request.timing, std::cerr, "semantic analysis");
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
            outcome.state = driver::CompilationOutcomeState::semantic_diagnostics;
            if (outcome.semantic_diagnostics.has_errors()) {
                return outcome;
            }

            stage = driver::CompilationStage::code_generation;
            outcome.state = driver::CompilationOutcomeState::backend;
            auto compilation = [&]() {
                StageTimer timer(request.timing, std::cerr, "backend total");
                return backend::compile(ast, analysis.program, tokens, outcome.output_path, outcome.backend_timings);
            }();
            if (!compilation) {
                outcome.failure = driver::CompilationFailure{driver::CompilationFailureKind::backend, stage,
                                                              compilation.error().message()};
                return outcome;
            }
        } catch (const std::exception& exception) {
            outcome.failure = driver::CompilationFailure{driver::CompilationFailureKind::exception, stage,
                                                          exception.what()};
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
    bool diagnostics_ascii = false;
    std::string diagnostics_name = "rich";
    std::string color_name = "auto";
    std::string hyperlinks_name = "auto";
    usize requested_width = 0;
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
    driver::DiagnosticPreferences diagnostic_preferences;
    diagnostic_preferences.format = *diagnostic_format(diagnostics_name);
    diagnostic_preferences.ascii = diagnostics_ascii;
    diagnostic_preferences.terminal_width = requested_width;
    if (color_name == "always") {
        diagnostic_preferences.color = driver::DiagnosticColorMode::always;
    } else if (color_name == "never" || diagnostics_name == "plain") {
        diagnostic_preferences.color = driver::DiagnosticColorMode::never;
    }
    if (hyperlinks_name == "always") {
        diagnostic_preferences.hyperlinks = driver::DiagnosticHyperlinkMode::always;
    } else if (hyperlinks_name == "never") {
        diagnostic_preferences.hyperlinks = driver::DiagnosticHyperlinkMode::never;
    }
    const driver::TimingPolicy timing{diagnostic_preferences.format != core::DiagnosticFormat::json};

    if (!has_output_path) {
        output_path = input_path;
#if defined(_WIN32)
        output_path.replace_extension(".exe");
#else
        output_path.replace_extension();
#endif
    }

    driver::CompilationReporter reporter(diagnostic_preferences, timing, std::cout, std::cerr);
    std::ifstream input = std::ifstream(input_path, std::ios::binary);
    if (!input) {
        return reporter.report_input_open_failure(input_path);
    }

    StageTimer total_timer(timing, std::cerr, "total");
    CompilationRequest request(input_path, output_path, std::move(source_paths), std::move(input), timing);
    const driver::CompilationOutcome outcome = compile_source(std::move(request));
    return reporter.report(outcome, input_path);
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    return run_compiler(argc, argv);
}
#else
int main(int argc, char** argv) { return run_compiler(argc, argv); }
#endif
