#include "compiler/compiler.hpp"

#include "frontend/syntax_highlighting.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/semantic.hpp"
#include "intermediate/source_graph.hpp"

#include <chrono>
#include <exception>
#include <expected>
#include <iterator>
#include <utility>

namespace compiler {
    // we dont want internal functions like these.
    namespace {
        // @GPT : stage timer needs a serious rework. like seriously its in a cpp and just some random shit ??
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

        struct ParsedCompilation {
            ParsedCompilation(const ParsedCompilation&) = delete;
            ParsedCompilation& operator=(const ParsedCompilation&) = delete;
            ParsedCompilation(ParsedCompilation&&) = default;
            ParsedCompilation& operator=(ParsedCompilation&&) = delete;

            intermediate::CinnabarAST ast;
            intermediate::SourceGraph source_graph;
            core::SourceFileId entry_source;

            ParsedCompilation(intermediate::CinnabarAST ast, intermediate::SourceGraph source_graph,
                              core::SourceFileId entry_source)
                : ast(std::move(ast)), source_graph(std::move(source_graph)), entry_source(entry_source) {}

            frontend::TokenBuffer& entry_tokens(CompilationStorage& storage) const {
                return storage.source_files.get(entry_source).tokens;
            }
        };

        std::expected<ParsedCompilation, CompilationFailure> load_and_parse(const CompilationRequest& request,
                                                                             CompilationResult& result) {
            CompilationStage stage = CompilationStage::source_loading;
            try {
                // @GPT : look at this shit. like the timer is all wrong. its so bad everyhwere
                std::string source = [&]() {
                    StageTimer timer(request.timing_sink, TimedStage::source_loading);
                    return std::string(std::istreambuf_iterator<char>(request.input), std::istreambuf_iterator<char>());
                }();
                frontend::SourceFileTable& source_files = result.storage->source_files;

                stage = CompilationStage::lexing;
                const core::SourceFileId entry_source = [&]() {
                    StageTimer timer(request.timing_sink, TimedStage::lexing);
                    return source_files.add(request.input_path, std::move(source));
                }();
                result.source_filename = frontend::source_path_to_utf8(source_files.get(entry_source).canonical_path);
                source_files.get(entry_source).highlights =
                    frontend::syntax_highlights(source_files.get(entry_source).tokens, entry_source);

                intermediate::CinnabarAST ast;
                stage = CompilationStage::parsing;
                intermediate::SourceGraph source_graph = [&]() {
                    intermediate::SourceGraphBuilder source_graph_builder(source_files, ast, result.source_diagnostics,
                                                                           request.source_paths);
                    StageTimer timer(request.timing_sink, TimedStage::source_registration_and_parsing);
                    return source_graph_builder.build(request.input_path);
                }();
                for (frontend::SourceFile& file : source_files.all()) {
                    // what ? if empty make full ? this should be already done
                    if (file.highlights.empty()) {
                        file.highlights = frontend::syntax_highlights(file.tokens, file.id);
                    }
                }
                return ParsedCompilation(std::move(ast), std::move(source_graph), entry_source);
            } catch (const std::exception& exception) {
                return std::unexpected(CompilationFailure{CompilationFailureKind::exception, stage, exception.what()});
            }
        }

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
                    if (ast.is<intermediate::ConceptDecl>(visible_declaration) ||
                        ast.is<intermediate::OperatorDecl>(visible_declaration) ||
                        ast.is<intermediate::VariableDecl>(visible_declaration) ||
                        ast.is<intermediate::VariableDeclGroup>(visible_declaration)) {
                        add_unsupported(visible_declaration.span,
                                        "Cross-file concept, operator, and global-variable visibility is not implemented");
                    } else if (ast.is<intermediate::FunctionDecl>(visible_declaration)) {
                        const intermediate::FunctionDecl& function = ast.get<intermediate::FunctionDecl>(visible_declaration);
                        const bool ordinary_free_function =
                            std::holds_alternative<intermediate::OrdinaryFunctionForm>(function.form) &&
                            !function.owner_class && !function.c_linkage && !function.is_variadic;
                        if (!function.template_parameters.empty() && !ordinary_free_function) {
                            add_unsupported(function.name_span,
                                            "This cross-file function-template form is not supported");
                        } else if (function.constraint && function.template_parameters.empty()) {
                            add_unsupported(function.name_span,
                                            "Cross-file constrained function visibility is not implemented");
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
        // @GPT : Copy seems weird... especially cuz its alr on the stack. uhh i suggest you jus reuse it like put the request into the result maybe?
        CompilationResult result;
        result.input_path = request.input_path;
        result.output_path = request.output_path;
        // @GPT : hardcoded shit
        result.artifact_kind = request.output_path.extension() == ".bc" ? ArtifactKind::bitcode : ArtifactKind::executable;
        std::expected<ParsedCompilation, CompilationFailure> parsed = load_and_parse(request, result);
        if (!parsed) {
            result.failure = std::move(parsed.error());
            return result;
        }
        ParsedCompilation& parsed_source = parsed.value();
        result.state = CompilationResultState::source_diagnostics;
        if (result.source_diagnostics.has_errors()) {
            return result;
        }

        CompilationStage stage = CompilationStage::semantic_analysis;
        try {
            frontend::TokenBuffer& tokens = parsed_source.entry_tokens(*result.storage);
            intermediate::AnalysisResult analysis = [&]() {
                StageTimer timer(request.timing_sink, TimedStage::semantic_analysis);
                return intermediate::analyze(parsed_source.ast, tokens,
                                             &parsed_source.source_graph.declaration_visibility());
            }();
            result.semantic_diagnostics = std::move(analysis.diagnostics);
            append_diagnostics(result.semantic_diagnostics,
                               validate_bootstrap_source_support(parsed_source.ast, parsed_source.source_graph));
            result.state = CompilationResultState::semantic_diagnostics;
            if (result.semantic_diagnostics.has_errors()) {
                return result;
            }

            stage = CompilationStage::code_generation;
            result.state = CompilationResultState::backend;
            auto backend_compilation = [&]() {
                StageTimer timer(request.timing_sink, TimedStage::backend_total);
                return backend::compile(parsed_source.ast, analysis.program, tokens, result.output_path,
                                        result.backend_timings);
            }();
            if (!backend_compilation) {
                result.failure = CompilationFailure{CompilationFailureKind::backend, stage,
                                                    backend_compilation.error().message()};
                return result;
            }
        } catch (const std::exception& exception) {
            result.failure = CompilationFailure{CompilationFailureKind::exception, stage, exception.what()};
        }

        return result;
    }
} // namespace compiler
