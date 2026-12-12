#include "compiler/compiler.hpp"

#include "frontend/syntax_highlighting.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/semantic.hpp"
#include "intermediate/source_graph.hpp"

#include <chrono>
#include <exception>
#include <iterator>
#include <string_view>
#include <utility>

namespace compiler {
    namespace {
        class StageTimer {
          public:
            StageTimer(const TimingSink& timing_sink, TimedStage stage)
                : timing_sink(timing_sink), stage(stage), start(std::chrono::steady_clock::now()) {}

            ~StageTimer() noexcept {
                if (!timing_sink) {
                    return;
                }
                const double elapsed =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                try {
                    timing_sink(TimingEvent{stage, elapsed});
                } catch (...) {
                    // Timing is observational; a failing sink must not interrupt compilation.
                }
            }

          private:
            const TimingSink& timing_sink;
            TimedStage stage;
            std::chrono::steady_clock::time_point start;
        };

        core::Diagnostics validate_bootstrap_source_support(const intermediate::CinnabarAST& ast,
                                                             const intermediate::SourceGraph& source_graph) {
            core::Diagnostics diagnostics;
            const auto add_unsupported = [&](core::SourceSpan span, std::string message) {
                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span, std::move(message));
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
            return diagnostics;
        }

        void append_diagnostics(core::Diagnostics& destination, core::Diagnostics source) {
            destination.errors.insert(destination.errors.end(), std::make_move_iterator(source.errors.begin()),
                                      std::make_move_iterator(source.errors.end()));
            destination.warnings.insert(destination.warnings.end(), std::make_move_iterator(source.warnings.begin()),
                                        std::make_move_iterator(source.warnings.end()));
        }
    } // namespace

    CompilationResult compile(CompilationRequest request) {
        CompilationResult result;
        result.input_path = request.input_path;
        result.output_path = request.output_path;
        result.artifact_kind = request.output_path.extension() == ".bc" ? ArtifactKind::bitcode : ArtifactKind::executable;
        CompilationStage stage = CompilationStage::source_loading;

        try {
            std::string source = [&]() {
                StageTimer timer(request.timing_sink, TimedStage::source_loading);
                return std::string(std::istreambuf_iterator<char>(request.input), std::istreambuf_iterator<char>());
            }();
            frontend::SourceFileTable& source_files = result.storage->source_files;

            stage = CompilationStage::lexing;
            result.entry_source = [&]() {
                StageTimer timer(request.timing_sink, TimedStage::lexing);
                return source_files.add(request.input_path, std::move(source));
            }();
            result.source_filename = frontend::source_path_to_utf8(source_files.get(result.entry_source).canonical_path);
            source_files.get(result.entry_source).highlights =
                frontend::syntax_highlights(source_files.get(result.entry_source).tokens, result.entry_source);

            intermediate::CinnabarAST ast;
            stage = CompilationStage::parsing;
            intermediate::SourceGraph source_graph = [&]() {
                intermediate::SourceGraphBuilder source_graph_builder(source_files, ast, result.source_diagnostics,
                                                                       std::move(request.source_paths));
                StageTimer timer(request.timing_sink, TimedStage::source_registration_and_parsing);
                return source_graph_builder.build(request.input_path);
            }();
            for (frontend::SourceFile& file : source_files.all()) {
                if (file.highlights.empty()) {
                    file.highlights = frontend::syntax_highlights(file.tokens, file.id);
                }
            }
            frontend::SourceFile& entry_file = source_files.get(result.entry_source);
            frontend::TokenBuffer& tokens = entry_file.tokens;
            result.state = CompilationResultState::source_diagnostics;
            if (result.source_diagnostics.has_errors()) {
                return result;
            }

            stage = CompilationStage::semantic_analysis;
            intermediate::AnalysisResult analysis = [&]() {
                StageTimer timer(request.timing_sink, TimedStage::semantic_analysis);
                return intermediate::analyze(ast, tokens, &source_graph.function_visibility());
            }();
            result.semantic_diagnostics = std::move(analysis.diagnostics);
            append_diagnostics(result.semantic_diagnostics, validate_bootstrap_source_support(ast, source_graph));
            result.state = CompilationResultState::semantic_diagnostics;
            if (result.semantic_diagnostics.has_errors()) {
                return result;
            }

            stage = CompilationStage::code_generation;
            result.state = CompilationResultState::backend;
            auto compilation = [&]() {
                StageTimer timer(request.timing_sink, TimedStage::backend_total);
                return backend::compile(ast, analysis.program, tokens, result.output_path, result.backend_timings);
            }();
            if (!compilation) {
                result.failure = CompilationFailure{CompilationFailureKind::backend, stage,
                                                    compilation.error().message()};
                return result;
            }
        } catch (const std::exception& exception) {
            result.failure = CompilationFailure{CompilationFailureKind::exception, stage, exception.what()};
        }

        return result;
    }
} // namespace compiler
