#include "compiler/compiler.hpp"

#include "core/scoped_timer.hpp"
#include "frontend/syntax_highlighting.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/semantic.hpp"
#include "intermediate/source_graph.hpp"

#include <exception>
#include <expected>
#include <iterator>
#include <utility>

namespace compiler {
    namespace detail {
        struct PhaseFailure {
            std::shared_ptr<CompilationContext> context;
            std::optional<CompilationFailure> failure;
        };

        struct LoadedSource {
            std::shared_ptr<CompilationContext> context;
            frontend::SourceFile::ID entry_source;
        };

        struct ParsedSources {
            std::shared_ptr<CompilationContext> context;
            intermediate::CinnabarAST ast;
            intermediate::SourceGraph source_graph;
            frontend::SourceFile::ID entry_source;
        };

        struct AnalyzedProgram {
            std::shared_ptr<CompilationContext> context;
            intermediate::CinnabarAST ast;
            intermediate::SourceGraph source_graph;
            intermediate::ir::Program program;
            frontend::SourceFile::ID entry_source;
        };

        PhaseReport& begin_phase(CompilationContext& context, std::string_view name) {
            context.report.phases.push_back(PhaseReport{.name = name});
            return context.report.phases.back();
        }

        CompilationFailure exception_failure(std::string_view phase, const std::exception& exception) {
            return CompilationFailure{CompilationFailureKind::exception, phase, exception.what()};
        }

        std::expected<LoadedSource, PhaseFailure> load_source(CompilationRequest& request) {
            auto context = std::make_shared<CompilationContext>();
            context->input_path = std::move(request.input_path);
            context->output_path = std::move(request.output_path);
            context->artifact_kind = request.artifact_kind;
            PhaseReport& phase = begin_phase(*context, "source loading and lexing");
            std::optional<double> phase_elapsed;
            core::ScopedTimer phase_timer{phase_elapsed};
            std::optional<double> source_loading_elapsed;
            std::optional<double> lexing_elapsed;
            bool source_loading_recorded = false;
            bool lexing_recorded = false;
            const auto record_source_loading = [&] {
                if (source_loading_elapsed && !source_loading_recorded) {
                    context->report.record_timing(TimingObservation{"source loading", *source_loading_elapsed});
                    source_loading_recorded = true;
                }
            };
            const auto record_lexing = [&] {
                if (lexing_elapsed && !lexing_recorded) {
                    context->report.record_timing(TimingObservation{"lexing", *lexing_elapsed});
                    lexing_recorded = true;
                }
            };
            try {
                std::string source;
                {
                    core::ScopedTimer timer{source_loading_elapsed};
                    source.assign(std::istreambuf_iterator<char>(request.input), std::istreambuf_iterator<char>());
                }
                record_source_loading();
                if (request.input.bad()) {
                    phase.outcome = PhaseOutcome::failed;
                    phase_timer.stop();
                    phase.elapsed_milliseconds = phase_elapsed;
                    return std::unexpected(PhaseFailure{
                        std::move(context), CompilationFailure{CompilationFailureKind::exception, phase.name, "Failed while reading source input"}});
                }

                frontend::SourceFile::ID entry_source;
                {
                    core::ScopedTimer timer{lexing_elapsed};
                    entry_source = context->storage.source_files.add(context->input_path, std::move(source));
                }
                record_lexing();
                frontend::SourceFile& entry_file = context->storage.source_files.get(entry_source);
                context->source_filename = frontend::source_path_to_utf8(entry_file.canonical_path);
                entry_file.highlights = frontend::syntax_highlights(entry_file.tokens, entry_source);
                phase_timer.stop();
                phase.elapsed_milliseconds = phase_elapsed;
                return LoadedSource{std::move(context), entry_source};
            } catch (const std::exception& exception) {
                record_source_loading();
                record_lexing();
                phase.outcome = PhaseOutcome::failed;
                phase_timer.stop();
                phase.elapsed_milliseconds = phase_elapsed;
                return std::unexpected(PhaseFailure{std::move(context), exception_failure(phase.name, exception)});
            }
        }

        std::expected<ParsedSources, PhaseFailure> parse_sources(LoadedSource loaded, const std::vector<std::filesystem::path>& source_paths) {
            PhaseReport& phase = begin_phase(*loaded.context, "source registration and parsing");
            std::optional<double> phase_elapsed;
            core::ScopedTimer phase_timer{phase_elapsed};
            std::optional<double> parsing_elapsed;
            bool parsing_recorded = false;
            const auto record_parsing = [&] {
                if (parsing_elapsed && !parsing_recorded) {
                    loaded.context->report.record_timing(TimingObservation{"source registration and parsing", *parsing_elapsed});
                    parsing_recorded = true;
                }
            };
            try {
                intermediate::CinnabarAST ast;
                intermediate::SourceGraphBuilder source_graph_builder(loaded.context->storage.source_files, ast, phase.diagnostics, source_paths);
                intermediate::SourceGraph source_graph = [&] {
                    core::ScopedTimer timer{parsing_elapsed};
                    return source_graph_builder.build(loaded.context->input_path);
                }();
                record_parsing();
                const std::shared_ptr<const void> source_owner{loaded.context, static_cast<const void*>(loaded.context.get())};
                for (const auto& source_file : loaded.context->storage.source_files.all()) {
                    loaded.context->syntax_plans.retain_source(source_owner, source_file->id, source_file->tokens);
                }
                for (const auto& source_file : loaded.context->storage.source_files.all()) {
                    frontend::SourceFile& file = *source_file;
                    if (file.highlights.empty()) {
                        file.highlights = frontend::syntax_highlights(file.tokens, file.id);
                    }
                }
                if (phase.diagnostics.has_errors()) {
                    phase.outcome = PhaseOutcome::failed;
                    phase_timer.stop();
                    phase.elapsed_milliseconds = phase_elapsed;
                    return std::unexpected(PhaseFailure{std::move(loaded.context), std::nullopt});
                }
                phase_timer.stop();
                phase.elapsed_milliseconds = phase_elapsed;
                return ParsedSources{std::move(loaded.context), std::move(ast), std::move(source_graph), loaded.entry_source};
            } catch (const std::exception& exception) {
                record_parsing();
                phase.outcome = PhaseOutcome::failed;
                phase_timer.stop();
                phase.elapsed_milliseconds = phase_elapsed;
                return std::unexpected(PhaseFailure{std::move(loaded.context), exception_failure(phase.name, exception)});
            }
        }

        core::Diagnostics validate_bootstrap_source_support(const intermediate::CinnabarAST& ast, const intermediate::SourceGraph& source_graph) {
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
                        ast.is<intermediate::ExportDecl>(declaration) ? ast.get<intermediate::ExportDecl>(declaration).declaration : declaration;
                    if (ast.is<intermediate::ConceptDecl>(visible_declaration) || ast.is<intermediate::OperatorDecl>(visible_declaration) ||
                        ast.is<intermediate::VariableDecl>(visible_declaration) || ast.is<intermediate::VariableDeclGroup>(visible_declaration)) {
                        add_unsupported(visible_declaration.span, "Cross-file concept, operator, and global-variable visibility is not implemented");
                    } else if (ast.is<intermediate::FunctionDecl>(visible_declaration)) {
                        const intermediate::FunctionDecl& function = ast.get<intermediate::FunctionDecl>(visible_declaration);
                        const bool ordinary_free_function = std::holds_alternative<intermediate::OrdinaryFunctionForm>(function.form) &&
                                                            !function.owner_class && !function.c_linkage && !function.is_variadic;
                        if (!function.template_parameters.empty() && !ordinary_free_function) {
                            add_unsupported(function.name_span, "This cross-file function-template form is not supported");
                        } else if (function.constraint && function.template_parameters.empty()) {
                            add_unsupported(function.name_span, "Cross-file constrained function visibility is not implemented");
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
            destination.information.insert(destination.information.end(), std::make_move_iterator(source.information.begin()),
                                           std::make_move_iterator(source.information.end()));
        }

        std::expected<AnalyzedProgram, PhaseFailure> analyze_program(ParsedSources parsed) {
            AnalyzedProgram analyzed{std::move(parsed.context), std::move(parsed.ast), std::move(parsed.source_graph), {}, parsed.entry_source};
            PhaseReport& phase = begin_phase(*analyzed.context, "semantic analysis");
            std::optional<double> phase_elapsed;
            core::ScopedTimer phase_timer{phase_elapsed};
            std::optional<double> semantic_elapsed;
            bool semantic_recorded = false;
            const auto record_semantic = [&] {
                if (semantic_elapsed && !semantic_recorded) {
                    analyzed.context->report.record_timing(TimingObservation{"semantic analysis", *semantic_elapsed});
                    semantic_recorded = true;
                }
            };
            try {
                frontend::TokenBuffer& tokens = analyzed.context->storage.source_files.get(analyzed.entry_source).tokens;
                {
                    core::ScopedTimer timer{semantic_elapsed};
                    intermediate::analyze(analyzed.ast, tokens, analyzed.program, phase.diagnostics, &analyzed.source_graph.declaration_visibility());
                }
                record_semantic();
                append_diagnostics(phase.diagnostics, validate_bootstrap_source_support(analyzed.ast, analyzed.source_graph));
                if (phase.diagnostics.has_errors()) {
                    phase.outcome = PhaseOutcome::failed;
                    phase_timer.stop();
                    phase.elapsed_milliseconds = phase_elapsed;
                    return std::unexpected(PhaseFailure{std::move(analyzed.context), std::nullopt});
                }
                phase_timer.stop();
                phase.elapsed_milliseconds = phase_elapsed;
                return std::move(analyzed);
            } catch (const std::exception& exception) {
                record_semantic();
                phase.outcome = PhaseOutcome::failed;
                phase_timer.stop();
                phase.elapsed_milliseconds = phase_elapsed;
                return std::unexpected(PhaseFailure{std::move(analyzed.context), exception_failure(phase.name, exception)});
            }
        }

        std::expected<CompilationSuccess, PhaseFailure> emit_artifact(AnalyzedProgram analyzed) {
            PhaseReport& phase = begin_phase(*analyzed.context, "code generation");
            std::optional<double> phase_elapsed;
            core::ScopedTimer phase_timer{phase_elapsed};
            std::optional<double> backend_elapsed;
            bool backend_recorded = false;
            const auto record_backend = [&] {
                if (backend_elapsed && !backend_recorded) {
                    analyzed.context->report.record_timing(TimingObservation{"backend total", *backend_elapsed});
                    backend_recorded = true;
                }
            };
            try {
                frontend::TokenBuffer& tokens = analyzed.context->storage.source_files.get(analyzed.entry_source).tokens;
                core::Result<void> compilation;
                {
                    core::ScopedTimer timer{backend_elapsed};
                    compilation = backend::compile(analyzed.ast, analyzed.program, tokens, analyzed.context->output_path,
                                                   analyzed.context->artifact_kind, phase.backend_timings);
                }
                record_backend();
                phase_timer.stop();
                phase.elapsed_milliseconds = phase_elapsed;
                if (!compilation) {
                    phase.outcome = PhaseOutcome::failed;
                    return std::unexpected(PhaseFailure{
                        std::move(analyzed.context), CompilationFailure{CompilationFailureKind::backend, phase.name, compilation.error().message()}});
                }
                ProducedArtifact artifact{analyzed.context->output_path, analyzed.context->artifact_kind};
                return CompilationSuccess{std::move(analyzed.context), std::move(artifact)};
            } catch (const std::exception& exception) {
                record_backend();
                phase_timer.stop();
                phase.elapsed_milliseconds = phase_elapsed;
                phase.outcome = PhaseOutcome::failed;
                return std::unexpected(PhaseFailure{std::move(analyzed.context), exception_failure(phase.name, exception)});
            }
        }

        CompilationFailureResult failure_result(PhaseFailure failure) {
            return CompilationFailureResult{std::move(failure.context), std::move(failure.failure)};
        }
    } // namespace detail

    CompilationResult compile(CompilationRequest request) {
        auto loaded = detail::load_source(request);
        if (!loaded) {
            return detail::failure_result(std::move(loaded.error()));
        }

        auto parsed = detail::parse_sources(std::move(*loaded), request.source_paths);
        if (!parsed) {
            return detail::failure_result(std::move(parsed.error()));
        }

        auto analyzed = detail::analyze_program(std::move(*parsed));
        if (!analyzed) {
            return detail::failure_result(std::move(analyzed.error()));
        }

        auto artifact = detail::emit_artifact(std::move(*analyzed));
        if (!artifact) {
            return detail::failure_result(std::move(artifact.error()));
        }

        return std::move(*artifact);
    }
} // namespace compiler
