#include "intermediate/native_symbol.hpp"
#include "driver/compilation_session.hpp"
#include "frontend/library/interface.hpp"
#include "frontend/ast/builder.hpp"
#include "frontend/grammar/language.hpp"
#include "frontend/source_registration.hpp"
#include "frontend/token_name.hpp"
#include "intermediate/instantiation/instantiator.hpp"
#include "intermediate/ast_lowerer.hpp"

#include <algorithm>
#include <set>
#include <vector>
#include <atomic>
#include <exception>
#include <thread>

void CompilationPhaseTimings::print_phase(std::ostream& output, const char* name,
                                          std::chrono::nanoseconds duration) const {
    const auto microseconds = std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
    output << "  " << name << ": " << microseconds << " us\n";
}

void CompilationPhaseTimings::print(std::ostream& output) const {
    output << "Compilation timings:\n";
    print_phase(output, "input read", input_read);
    print_phase(output, "built-in registration", builtin_registration);
    print_phase(output, "lexing", lexing);
    print_phase(output, "include and import registration", source_registration);
    print_phase(output, "grammar setup", grammar_setup);
    print_phase(output, "parsing", parsing);
    output << "Parser statistics:\n";
    output << "  tokens: " << parser_statistics.tokens << '\n';
    output << "  descriptors created: " << parser_statistics.descriptors_created << '\n';
    output << "  descriptors processed: " << parser_statistics.descriptors_processed << '\n';
    output << "  GSS nodes: " << parser_statistics.gss_nodes << '\n';
    output << "  SPPF nodes: " << parser_statistics.sppf_nodes << '\n';
#if defined(CRUCIBLE_PARSER_PROFILE)
    print_phase(output, "descriptor dispatch", std::chrono::nanoseconds(parser_statistics.descriptor_dispatch_ns));
    print_phase(output, "worklist operations", std::chrono::nanoseconds(parser_statistics.worklist_ns));
    print_phase(output, "GSS operations", std::chrono::nanoseconds(parser_statistics.gss_ns));
    print_phase(output, "SPPF intern", std::chrono::nanoseconds(parser_statistics.sppf_intern_ns));
    print_phase(output, "SPPF packing", std::chrono::nanoseconds(parser_statistics.sppf_pack_ns));
    print_phase(output, "SPPF combine", std::chrono::nanoseconds(parser_statistics.sppf_combine_ns));
    output << "  worklist add attempts: " << parser_statistics.worklist_add_attempts << '\n';
    output << "  worklist duplicate attempts: " << parser_statistics.worklist_add_duplicates << '\n';
    output << "  worklist maximum pending: " << parser_statistics.worklist_max_size << '\n';
    output << "  GSS edges created / comparisons: " << parser_statistics.gss_edges_created << " / "
           << parser_statistics.gss_edge_comparisons << '\n';
    output << "  GSS completion attempts / duplicates / created: " << parser_statistics.gss_completion_attempts << " / "
           << parser_statistics.gss_completion_duplicates << " / " << parser_statistics.gss_completions_created << '\n';
    output << "  SPPF intern hits / misses: " << parser_statistics.sppf_intern_hits << " / "
           << parser_statistics.sppf_intern_misses << '\n';
    output << "  packed nodes created / duplicate attempts: " << parser_statistics.packed_nodes_created << " / "
           << parser_statistics.packed_node_duplicates << '\n';
    output << "  busiest productions: production/result-rule/descriptors/packed/accepted-packed\n";
    std::vector<std::uint8_t> reported(parser_statistics.descriptors_by_production.size());
    for (usize rank = 0; rank < 12; ++rank) {
        usize busiest = reported.size();
        std::uint64_t busiest_count = 0;
        for (usize index = 0; index < reported.size(); ++index) {
            if (reported[index] == 0 && parser_statistics.descriptors_by_production[index] > busiest_count) {
                busiest = index;
                busiest_count = parser_statistics.descriptors_by_production[index];
            }
        }
        if (busiest == reported.size()) {
            break;
        }
        reported[busiest] = 1;
        const std::uint64_t result_rule = busiest < parser_statistics.production_rules.size()
            ? parser_statistics.production_rules[busiest] : 0;
        const std::uint64_t packed_count = busiest < parser_statistics.packed_by_production.size()
            ? parser_statistics.packed_by_production[busiest] : 0;
        const std::uint64_t accepted_count = busiest < parser_statistics.accepted_packed_by_production.size()
            ? parser_statistics.accepted_packed_by_production[busiest] : 0;
        output << "    " << busiest + 1 << '/' << result_rule << '/' << busiest_count << '/'
               << packed_count << '/' << accepted_count << '\n';
    }
#endif
    print_phase(output, "AST construction", ast_construction);
    print_phase(output, "intermediate lowering and instantiation", intermediate_lowering);
    print_phase(output, "LLVM setup", backend.llvm_setup);
    print_phase(output, "IR to LLVM lowering", backend.ir_lowering);
    print_phase(output, "LLVM verification", backend.verification);
    print_phase(output, "artifact emission", backend.artifact_emission);
    print_phase(output, "linking", backend.linking);
    print_phase(output, "total", total);
    output << "Session work (full-pass baseline):\n"
           << "  files lexed: " << files_lexed << "\n"
           << "  tokens lexed: " << tokens_lexed << "\n"
           << "  files parsed: " << files_parsed << "\n"
           << "  AST files built: " << ast_files_built << "\n"
           << "  intermediate passes: " << intermediate_passes << "\n"
           << "  backend passes: " << backend_passes << "\n"
           << "  interner symbols: " << interner_symbols << "\n"
           << "  interner bytes: " << interner_bytes << "\n"
           << "  interner reclaimed: " << (interner_reclaimed ? "yes" : "no") << "\n";
}

namespace driver {
CompilationSession::CompilationSession(ArtifactEmitter emitter)
    : identifiers(std::make_unique<IdentifierTable>()), emitter(emitter) {}

RevisionID CompilationSession::open_project(ProjectSettings settings) {
    std::lock_guard lock(mutex);
    if (settings.entry.empty()) throw std::invalid_argument("project entry is empty");
    auto target=settings.target;target.optimization="backend-default";
    if(target!=TargetSettings{} || (settings.target.optimization!="backend-default"&&settings.target.optimization!="O0"&&settings.target.optimization!="O2"))
        throw std::invalid_argument("unsupported host target configuration");
    settings.entry = frontend::SourceFileTable::canonicalize(settings.entry);
    for (auto& directory : settings.source_paths)
        directory = frontend::SourceFileTable::canonicalize(directory);
    for(auto& path:settings.sources)path=frontend::SourceFileTable::canonicalize(path);
    for(auto& path:settings.include_paths)path=frontend::SourceFileTable::canonicalize(path);
    for(auto& path:settings.library_paths)path=frontend::SourceFileTable::canonicalize(path);
    for(auto& path:settings.provider_paths)path=frontend::SourceFileTable::canonicalize(path);
    for(auto& provider:settings.providers)provider.path=frontend::SourceFileTable::canonicalize(provider.path);
    for(auto& [name,path]:settings.project_libraries)path=frontend::SourceFileTable::canonicalize(path);
    if(!settings.foreign_link.empty())settings.foreign_link=frontend::SourceFileTable::canonicalize(settings.foreign_link);
    if(!settings.foreign_runtime.empty())settings.foreign_runtime=frontend::SourceFileTable::canonicalize(settings.foreign_runtime);
    project = std::move(settings);
    identifiers = std::make_unique<IdentifierTable>();
    return documents.reset();
}

RevisionID CompilationSession::update_document(const std::filesystem::path& path, std::string contents) {
    std::lock_guard lock(mutex);
    if (!project) throw std::logic_error("no open project");
    return documents.update(path, std::move(contents));
}

RevisionID CompilationSession::remove_document(const std::filesystem::path& path) {
    std::lock_guard lock(mutex);
    if (!project) throw std::logic_error("no open project");
    return documents.remove(path);
}

RevisionID CompilationSession::close_document(const std::filesystem::path& path) {
    std::lock_guard lock(mutex);
    if (!project) throw std::logic_error("no open project");
    return documents.close(path);
}

void CompilationSession::close_project() {
    std::lock_guard lock(mutex);
    project.reset();
    documents.reset();
    identifiers = std::make_unique<IdentifierTable>();
}

RevisionID CompilationSession::revision() const {
    std::lock_guard lock(mutex);
    return documents.revision();
}

CompilationResult CompilationSession::check(core::DiagnosticOptions diagnostics, std::stop_token cancellation) {
    return compile(CompileRequest{std::move(diagnostics), {}, {}, cancellation});
}

CompilationResult CompilationSession::validate(core::DiagnosticOptions diagnostics, std::stop_token cancellation) {
    return compile(CompileRequest{std::move(diagnostics), {}, {}, cancellation, true});
}

CompilationResult CompilationSession::request_artifact(backend::ArtifactKind artifact, std::filesystem::path output,
                                                        core::DiagnosticOptions diagnostics, std::stop_token cancellation) {
    return compile(CompileRequest{std::move(diagnostics), artifact, std::move(output), cancellation});
}

CompilationResult CompilationSession::compile(CompileRequest request) {
    std::lock_guard lock(mutex);
    const auto compilation_started = std::chrono::steady_clock::now();
    CompilationResult result;
    result.revision = documents.revision();
    auto& phase_timings = result.timings;
    if (!project) {
        result.message = "no open project";
        return result;
    }
    result.settings = *project;
    if (request.cancellation.stop_requested()) {
        result.status = CompilationStatus::cancelled;
        return result;
    }
    if (request.artifact && *request.artifact!=backend::ArtifactKind::library_interface && !emitter) {
        result.message = "no native artifact emitter configured";
        return result;
    }

    // No persistent token/AST/IR IDs exist yet, so reclamation is safe between
    // passes. A large single revision may exceed the policy until the next pass.
    if (identifiers->storage_bytes() > project->interner_byte_limit ||
        identifiers->size() > project->interner_symbol_limit) {
        identifiers = std::make_unique<IdentifierTable>();
        phase_timings.interner_reclaimed = true;
    }
    auto& interner = *identifiers;
    DocumentStore::Capture capture;
    core::Diagnostics diagnostics;
    const auto reader = [&](const std::filesystem::path& path) {
        const auto started = std::chrono::steady_clock::now();
        auto contents = documents.read(capture, path);
        phase_timings.input_read += std::chrono::steady_clock::now() - started;
        return contents;
    };
    frontend::SourceFileTable sources{interner,reader,project->frontends,project->defines};
    sources.collect_semantic = request.semantic_highlighting;
    sources.lexical_caches = request.lexical_caches;
    const auto finish = [&](CompilationStatus status) -> CompilationResult {
        result.status = status;
        phase_timings.files_lexed = sources.lexed_files();
        phase_timings.tokens_lexed = sources.lexed_tokens();
        phase_timings.lexing = sources.lexing_duration();
        phase_timings.interner_symbols = interner.size();
        phase_timings.interner_bytes = interner.storage_bytes();
        if (status != CompilationStatus::cancelled) {
            if (request.semantic_highlighting) {
                std::map<std::filesystem::path, usize> projected_sources;
                for (const auto& file : sources.all())
                    if (!file->editor_source_path.empty()) ++projected_sources[file->editor_source_path];
                for (const auto& file : sources.all()) {
                    const auto path = file->navigation_path();
                    if (path.empty()) continue; // Binary interfaces have no editor source file.
                    // Do not mix editor marks from multiple compilation environments.
                    // A directly registered source always keeps its own environment.
                    if (path != file->canonical_path && (sources.find(path) || projected_sources[path] != 1)) continue;
                    auto& marks = result.semantic[path];
                    for (const auto& directive : file->directives) {
                        auto target = frontend::directive_destination(sources, *file, directive);
                        if (!target) continue;
                        result.navigation[path].push_back({directive.offset, directive.length,
                            CompilationResult::Location {target->path, target->offset, target->length}, {}, false});
                    }
                    const auto location = [&](SourceSpan span) -> std::optional<CompilationResult::Location> {
                        if (!sources.contains(span.file)) return {};
                        auto destination = sources.get(span.file).navigation_path();
                        if (destination.empty()) return {};
                        return CompilationResult::Location {std::move(destination), span.offset, span.length};
                    };
                    for (const auto& [offset, mark] : file->semantic) {
                        auto highlight = mark;
                        highlight.definition = {}; highlight.type_definition = {};
                        marks.push_back(highlight);
                        auto definition = location(mark.definition), type = location(mark.type_definition);
                        if (definition || type) result.navigation[path].push_back(
                            {offset, mark.length, std::move(definition), std::move(type),
                             !mark.conflicting_definition && (mark.declaration || mark.kind == core::SemanticKind::class_name)});
                    }
                }
            }
            result.inputs = documents.commit(std::move(capture));
            result.revision = documents.revision();
            if (diagnostics.has_errors() || diagnostics.has_warnings() || diagnostics.has_information())
                result.diagnostics = frontend::render_source_diagnostics(sources, diagnostics, request.diagnostics);
        }
        phase_timings.total = std::chrono::steady_clock::now() - compilation_started;
        return std::move(result);
    };

    // Preserve the original registration/AST/lowering ordering and fresh
    // Program per invocation. Intermediate and AST storage are not cached.
    const auto builtin_registration_started = std::chrono::steady_clock::now();
    intermediate::Program intermediate_program{interner};
    intermediate_program.optimization=project->target.optimization;
    phase_timings.builtin_registration = std::chrono::steady_clock::now() - builtin_registration_started;
    frontend::SourceFile::ID source_id;
    try {
        if (!sources.source_exists(project->entry)) {
            result.message = "cannot open source file '" + project->entry.string() + "'";
            return finish(CompilationStatus::input_error);
        }
        source_id = sources.load(project->entry);
    } catch (const std::exception& error) {
        result.message = error.what();
        return finish(CompilationStatus::input_error);
    }

    const auto registration_started = std::chrono::steady_clock::now();
    const auto pre_registration_lex = sources.lexing_duration();
    const auto pre_registration_input = phase_timings.input_read;
    try {
        const auto header=[](const auto& path){auto ext=path.extension().string();return ext==".h"||ext==".hh"||ext==".hpp"||ext==".hxx"||ext==".inc"||ext==".inl";};
        std::set<std::filesystem::path> scanned_sources,scanned_headers;
        auto collect=[&](auto&& self,const std::filesystem::path& path,bool headers_only)->void {
            auto& scanned=headers_only?scanned_headers:scanned_sources;
            if(!scanned.insert(path).second)return;
            if(scanned.size()>16384)throw std::runtime_error("too many target source inputs");
            if(std::filesystem::is_directory(path)){
                auto listing=documents.read_directory(capture,path);
                for(std::size_t offset=0;offset<listing.size();){auto end=listing.find('\0',offset);auto entry=path/listing.substr(offset+1,end-offset-1);offset=end+1;
                    if(std::filesystem::is_directory(entry)||header(entry)||(!headers_only&&(entry.extension()==".cb"||sources.has_foreign_frontend(entry))))self(self,entry,headers_only);}
            }else if(!std::filesystem::exists(path)&&(headers_only||path.extension().empty())){
                documents.read_directory(capture,path);throw std::runtime_error("missing source or include directory: "+path.string());
            }else if(header(path)){if(!reader(path))throw std::runtime_error("missing native header: "+path.string());}
            else if(!headers_only){
                if(path.extension()!=".cb"&&!sources.has_foreign_frontend(path))throw std::runtime_error("no frontend configured for "+path.string());
                sources.load(path);
            }else throw std::runtime_error("expected include directory: "+path.string());
        };
        for(const auto& path:project->sources)collect(collect,path,false);
        for(const auto& path:project->include_paths)collect(collect,path,true);
    }catch(const std::exception& e){result.message=e.what();return finish(CompilationStatus::input_error);}
    frontend::library::Search search{project->library_paths,project->provider_paths,project->providers,project->project_libraries,project->project_contracts,project->library_name,project->defines};
    // Never use source-only interfaces to produce a native artifact.
    search.editor_only = project->editor_only && request.semantic_highlighting && !request.artifact;
    if (search.editor_only) {
        search.editor_projects = project->editor_projects;
        search.read_directory = [&](const std::filesystem::path& path) {
            return documents.read_directory(capture, path);
        };
    }
    try {
    frontend::register_source_closure(sources, source_id, project->source_paths, diagnostics);
    if(!diagnostics.has_errors()){auto discovered=frontend::library::discover_sources(search,reader,sources,source_id,project->source_paths,diagnostics);if(!discovered)diagnostics.errors.push_back(discovered.error());}
    } catch (const std::exception& e) { result.message=e.what(); return finish(CompilationStatus::input_error); }
    phase_timings.source_registration = std::chrono::steady_clock::now() - registration_started
        - (sources.lexing_duration() - pre_registration_lex) - (phase_timings.input_read - pre_registration_input);
    if (request.cancellation.stop_requested()) return finish(CompilationStatus::cancelled);
    if (diagnostics.has_errors() && !request.semantic_highlighting) return finish(CompilationStatus::diagnostics_error);

    if (!grammar) {
        const auto started = std::chrono::steady_clock::now();
        grammar.emplace(frontend::ast::make_grammar());
        phase_timings.grammar_setup = std::chrono::steady_clock::now() - started;
    }
    const auto& grammar = *this->grammar;
    const frontend::parser parser{grammar};
    frontend::ast::ast_context context;
    for (const auto& link : project->native_links) {
        for (const auto& [name, directory] : project->project_libraries) {
            if (frontend::SourceFileTable::canonicalize(link.parent_path()) != frontend::SourceFileTable::canonicalize(directory)) continue;
            if (search.editor_projects.contains(name) || reader(directory / (name + ".cbi")))
                sources.add_library_dependency(name);
        }
    }
    auto libraries=frontend::library::load(search,reader,sources,context,intermediate_program);
    if(!libraries){diagnostics.errors.push_back(libraries.error());return finish(CompilationStatus::diagnostics_error);}
    frontend::ast::ast_builder builder(context, sources, diagnostics);
    std::vector<std::pair<frontend::SourceFile::ID, frontend::parse_result>> parsed_files;
    std::vector<const frontend::SourceFile*> parse_inputs;
    for (const auto& file : sources.all())
        if (!file->interface_only && !file->foreign_source) parse_inputs.push_back(file.get());

    // Parser engines own their worklists, forests and statistics. The grammar
    // and token buffers are immutable here. Join all engines before entering
    // the environment-indexing/AST phase, which mutates the shared interner.
    std::vector<std::optional<frontend::parse_result>> parallel_results;
    if (request.semantic_highlighting && parse_inputs.size() > 1) {
        const auto started = std::chrono::steady_clock::now();
        parallel_results.resize(parse_inputs.size());
        std::vector<std::exception_ptr> failures(parse_inputs.size());
        std::atomic<usize> next_file{};
        const auto count = std::min<usize>({parse_inputs.size(), 4, std::max(1u, std::thread::hardware_concurrency())});
        std::vector<std::jthread> workers;
        workers.reserve(count);
        for (usize worker = 0; worker < count; ++worker) {
            workers.emplace_back([&] {
                while (!request.cancellation.stop_requested()) {
                    auto index = next_file.fetch_add(1, std::memory_order_relaxed);
                    if (index >= parse_inputs.size()) break;
                    try {
                        parallel_results[index].emplace(parser.parse_complete(
                            frontend::grammar::language_rules::translation_unit(), parse_inputs[index]->tokens));
                    } catch (...) { failures[index] = std::current_exception(); }
                }
            });
        }
        for (auto& worker : workers) worker.join();
        phase_timings.parsing += std::chrono::steady_clock::now() - started;
        if (request.cancellation.stop_requested()) return finish(CompilationStatus::cancelled);
        for (const auto& failure : failures) if (failure) std::rethrow_exception(failure);
    }
    for (usize index = 0; index < parse_inputs.size(); ++index) {
        if (request.cancellation.stop_requested()) return finish(CompilationStatus::cancelled);
        ++phase_timings.files_parsed;
        const frontend::SourceFile& source_file = *parse_inputs[index];
        const auto parsing_started = std::chrono::steady_clock::now();
        auto parsed = parallel_results.empty()
            ? parser.parse_complete(frontend::grammar::language_rules::translation_unit(), source_file.tokens)
            : std::move(*parallel_results[index]);
        if (parallel_results.empty()) phase_timings.parsing += std::chrono::steady_clock::now() - parsing_started;
        phase_timings.parser_statistics.tokens += parsed.statistics.tokens;
        phase_timings.parser_statistics.descriptors_created += parsed.statistics.descriptors_created;
        phase_timings.parser_statistics.descriptors_processed += parsed.statistics.descriptors_processed;
        phase_timings.parser_statistics.gss_nodes += parsed.statistics.gss_nodes;
        phase_timings.parser_statistics.sppf_nodes += parsed.statistics.sppf_nodes;
#if defined(CRUCIBLE_PARSER_PROFILE)
        phase_timings.parser_statistics.descriptor_dispatch_ns += parsed.statistics.descriptor_dispatch_ns;
        phase_timings.parser_statistics.worklist_ns += parsed.statistics.worklist_ns;
        phase_timings.parser_statistics.gss_ns += parsed.statistics.gss_ns;
        phase_timings.parser_statistics.sppf_intern_ns += parsed.statistics.sppf_intern_ns;
        phase_timings.parser_statistics.sppf_pack_ns += parsed.statistics.sppf_pack_ns;
        phase_timings.parser_statistics.sppf_combine_ns += parsed.statistics.sppf_combine_ns;
        phase_timings.parser_statistics.worklist_add_attempts += parsed.statistics.worklist_add_attempts;
        phase_timings.parser_statistics.worklist_add_duplicates += parsed.statistics.worklist_add_duplicates;
        if (phase_timings.parser_statistics.worklist_max_size < parsed.statistics.worklist_max_size) {
            phase_timings.parser_statistics.worklist_max_size = parsed.statistics.worklist_max_size;
        }
        phase_timings.parser_statistics.gss_edge_comparisons += parsed.statistics.gss_edge_comparisons;
        phase_timings.parser_statistics.gss_completion_attempts += parsed.statistics.gss_completion_attempts;
        phase_timings.parser_statistics.gss_completion_duplicates += parsed.statistics.gss_completion_duplicates;
        phase_timings.parser_statistics.gss_edges_created += parsed.statistics.gss_edges_created;
        phase_timings.parser_statistics.gss_completions_created += parsed.statistics.gss_completions_created;
        phase_timings.parser_statistics.sppf_intern_hits += parsed.statistics.sppf_intern_hits;
        phase_timings.parser_statistics.sppf_intern_misses += parsed.statistics.sppf_intern_misses;
        phase_timings.parser_statistics.packed_nodes_created += parsed.statistics.packed_nodes_created;
        phase_timings.parser_statistics.packed_node_duplicates += parsed.statistics.packed_node_duplicates;
        if (phase_timings.parser_statistics.production_rules.empty()) {
            phase_timings.parser_statistics.production_rules = parsed.statistics.production_rules;
        }
        if (phase_timings.parser_statistics.descriptors_by_production.size() < parsed.statistics.descriptors_by_production.size()) {
            phase_timings.parser_statistics.descriptors_by_production.resize(parsed.statistics.descriptors_by_production.size());
            phase_timings.parser_statistics.packed_by_production.resize(parsed.statistics.packed_by_production.size());
            phase_timings.parser_statistics.accepted_packed_by_production.resize(parsed.statistics.accepted_packed_by_production.size());
        }
        for (usize index = 0; index < parsed.statistics.descriptors_by_production.size(); ++index) {
            phase_timings.parser_statistics.descriptors_by_production[index] += parsed.statistics.descriptors_by_production[index];
            phase_timings.parser_statistics.packed_by_production[index] += parsed.statistics.packed_by_production[index];
            phase_timings.parser_statistics.accepted_packed_by_production[index] += parsed.statistics.accepted_packed_by_production[index];
        }
#endif
        if (parsed.roots.empty()) {
            const usize token_index = parsed.failure ? std::min<usize>(parsed.failure->token_index, source_file.tokens.size() - 1)
                                                     : source_file.tokens.size() - 1;
            const frontend::Token& token = source_file.tokens[token_index];
            const usize position = token.offset + (parsed.failure ? parsed.failure->byte_offset : 0);
            const usize length = token.kind == frontend::Token::Kind::end_of_file ? 0 : token.length;
            // A missing import target belongs to the import, not the next declaration.
            if (token_index > 0 && source_file.tokens[token_index - 1].kind == frontend::Token::Kind::kw_import &&
                token.kind != frontend::Token::Kind::string_literal && token.kind != frontend::Token::Kind::punc_lchevron) {
                const auto& keyword = source_file.tokens[token_index - 1];
                diagnostics.errors.emplace_back(core::ErrorCode::UnexpectedToken,
                    SourceSpan{keyword.offset, keyword.length, source_file.id},
                    "missing import target; expected a quoted file path or '<module>' after 'import'");
                continue;
            }
            std::string message = token.kind == frontend::Token::Kind::end_of_file ? "unexpected end of file" : "unexpected token";
            if (parsed.failure && !parsed.failure->expected.empty()) {
                message += "; expected ";
                const auto is_builtin_type = [](frontend::Token::Kind expected) {
                    switch (expected) {
                    case frontend::Token::Kind::kw_void:
                    case frontend::Token::Kind::kw_bool:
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
                    case frontend::Token::Kind::kw_ptrdiff:
                    case frontend::Token::Kind::kw_usize:
                    case frontend::Token::Kind::kw_f32:
                    case frontend::Token::Kind::kw_f64:
                    case frontend::Token::Kind::kw_char:
                    case frontend::Token::Kind::kw_wchar:
                    case frontend::Token::Kind::kw_wwchar:
                        return true;
                    default:
                        return false;
                    }
                };
                const usize builtin_type_count = static_cast<usize>(std::count_if(
                    parsed.failure->expected.begin(), parsed.failure->expected.end(), is_builtin_type));
                const bool summarize_type = builtin_type_count >= 12 &&
                    std::find(parsed.failure->expected.begin(), parsed.failure->expected.end(), frontend::Token::Kind::identifier) !=
                        parsed.failure->expected.end();
                std::vector<std::string> expected_names;
                if (summarize_type) {
                    expected_names.push_back("type");
                }
                for (frontend::Token::Kind expected : parsed.failure->expected) {
                    if (summarize_type && (is_builtin_type(expected) || expected == frontend::Token::Kind::identifier)) {
                        continue;
                    }
                    std::string name{frontend::token_name(expected)};
                    bool quote_name = true;
                    switch (expected) {
                    case frontend::Token::Kind::punc_plusplus: name = "++"; break;
                    case frontend::Token::Kind::punc_minusminus: name = "--"; break;
                    case frontend::Token::Kind::punc_equalequal: name = "=="; break;
                    case frontend::Token::Kind::punc_exclamationequal: name = "!="; break;
                    case frontend::Token::Kind::punc_lchevron_equal: name = "<="; break;
                    case frontend::Token::Kind::punc_rchevron_equal: name = ">="; break;
                    case frontend::Token::Kind::punc_ampersandampersand: name = "&&"; break;
                    case frontend::Token::Kind::punc_pipepipe: name = "||"; break;
                    case frontend::Token::Kind::punc_plusequal: name = "+="; break;
                    case frontend::Token::Kind::punc_minusequal: name = "-="; break;
                    case frontend::Token::Kind::punc_starequal: name = "*="; break;
                    case frontend::Token::Kind::punc_slashequal: name = "/="; break;
                    case frontend::Token::Kind::punc_percentequal: name = "%="; break;
                    case frontend::Token::Kind::punc_ampersandequal: name = "&="; break;
                    case frontend::Token::Kind::punc_pipeequal: name = "|="; break;
                    case frontend::Token::Kind::punc_caretequal: name = "^="; break;
                    case frontend::Token::Kind::punc_lchevron_lchevron: name = "<<"; break;
                    case frontend::Token::Kind::punc_rchevron_rchevron: name = ">>"; break;
                    case frontend::Token::Kind::punc_lchevron_lchevron_equal: name = "<<="; break;
                    case frontend::Token::Kind::punc_rchevron_rchevron_equal: name = ">>="; break;
                    case frontend::Token::Kind::punc_spaceship: name = "<=>"; break;
                    case frontend::Token::Kind::punc_questionquestion: name = "??"; break;
                    case frontend::Token::Kind::punc_dotstar: name = ".*"; break;
                    case frontend::Token::Kind::punc_at: name = "@"; break;
                    case frontend::Token::Kind::punc_dollar: name = "$"; break;
                    case frontend::Token::Kind::punc_arrow: name = "->"; break;
                    case frontend::Token::Kind::punc_arrowstar: name = "->*"; break;
                    case frontend::Token::Kind::punc_left_arrow: name = "<-"; break;
                    case frontend::Token::Kind::punc_coloncolon: name = "::"; break;
                    case frontend::Token::Kind::punc_ellipsis: name = "..."; break;
                    case frontend::Token::Kind::punc_plus: name = "+"; break;
                    case frontend::Token::Kind::punc_minus: name = "-"; break;
                    case frontend::Token::Kind::punc_star: name = "*"; break;
                    case frontend::Token::Kind::punc_slash: name = "/"; break;
                    case frontend::Token::Kind::punc_percent: name = "%"; break;
                    case frontend::Token::Kind::punc_ampersand: name = "&"; break;
                    case frontend::Token::Kind::punc_pipe: name = "|"; break;
                    case frontend::Token::Kind::punc_caret: name = "^"; break;
                    case frontend::Token::Kind::punc_tilde: name = "~"; break;
                    case frontend::Token::Kind::punc_exclamation: name = "!"; break;
                    case frontend::Token::Kind::punc_lchevron: name = "<"; break;
                    case frontend::Token::Kind::punc_rchevron: name = ">"; break;
                    case frontend::Token::Kind::punc_equal: name = "="; break;
                    case frontend::Token::Kind::punc_dot: name = "."; break;
                    case frontend::Token::Kind::punc_comma: name = ","; break;
                    case frontend::Token::Kind::punc_semicolon: name = ";"; break;
                    case frontend::Token::Kind::punc_colon: name = ":"; break;
                    case frontend::Token::Kind::punc_question: name = "?"; break;
                    case frontend::Token::Kind::punc_lbracket: name = "["; break;
                    case frontend::Token::Kind::punc_rbracket: name = "]"; break;
                    case frontend::Token::Kind::punc_lbrace: name = "{"; break;
                    case frontend::Token::Kind::punc_rbrace: name = "}"; break;
                    case frontend::Token::Kind::punc_lparen: name = "("; break;
                    case frontend::Token::Kind::punc_rparen: name = ")"; break;
                    case frontend::Token::Kind::end_of_file: name = "end of file"; quote_name = false; break;
                    default:
                        if (name.starts_with("kw_")) name.erase(0, 3);
                        std::replace(name.begin(), name.end(), '_', ' ');
                        break;
                    }
                    expected_names.push_back(quote_name ? "'" + name + "'" : name);
                }
                for (usize index = 0; index < expected_names.size(); ++index) {
                    if (index > 0) {
                        message += index + 1 == expected_names.size() ? " or " : ", ";
                    }
                    message += expected_names[index];
                }
            }
            const bool missing_closer = parsed.failure &&
                std::find(parsed.failure->expected.begin(), parsed.failure->expected.end(), frontend::Token::Kind::punc_rparen) !=
                    parsed.failure->expected.end() && token.kind == frontend::Token::Kind::punc_semicolon;
            diagnostics.errors.emplace_back(token.kind == frontend::Token::Kind::end_of_file || missing_closer
                                                ? core::ErrorCode::UnexpectedEOF
                                                : core::ErrorCode::UnexpectedToken,
                                            SourceSpan{position, length, source_file.id}, std::move(message));
            continue;
        }
        if (request.cancellation.stop_requested()) return finish(CompilationStatus::cancelled);
        auto indexed = builder.index_environment(grammar, parsed.forest, parsed.roots.front(), source_file.id);
        if (!indexed) diagnostics.errors.push_back(indexed.error());
        parsed_files.emplace_back(source_file.id, std::move(parsed));
    }
    if (diagnostics.has_errors() && !request.semantic_highlighting) return finish(CompilationStatus::diagnostics_error);
    for (auto& [file, parsed] : parsed_files) {
        if (request.cancellation.stop_requested()) return finish(CompilationStatus::cancelled);
        ++phase_timings.ast_files_built;
        const auto ast_started = std::chrono::steady_clock::now();
        auto built = builder.build(grammar, parsed.forest, parsed.roots.front(), file);
        phase_timings.ast_construction += std::chrono::steady_clock::now() - ast_started;
        if (!built) {
            diagnostics.errors.push_back(built.error());
        }
    }

    if (request.cancellation.stop_requested()) return finish(CompilationStatus::cancelled);
    if (diagnostics.has_errors()) return finish(CompilationStatus::diagnostics_error);
    std::unordered_map<frontend::SourceFile::ID,usize,frontend::SourceFile::ID::Hash> ordinals;
    for(auto& fn:context.declarations.pool<frontend::ast::decl::Function>()){
        auto ordinal=ordinals[fn.span.file]++;
        const auto& source=sources.get(fn.span.file);
        if(!source.imported_library_source)continue;
        if(auto symbol=source.library_symbols.find(ordinal);symbol!=source.library_symbols.end()){
            if (!fn.function_abi.empty()) {
                const auto name = interner.find(fn.name);
                const auto separator = name.rfind("::");
                const auto native = separator == std::string_view::npos ? name : name.substr(separator + 2);
                if (native != symbol->second) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, fn.span, "CBI foreign symbol does not match declaration");
                    continue;
                }
            }
            fn.external=true;fn.native_symbol=symbol->second;fn.dynamic_import=source.library_dynamic;
        }
    }
    frontend::validate_module_imports(sources,diagnostics);
    if(diagnostics.has_errors())return finish(CompilationStatus::diagnostics_error);
    if (!request.artifact && !request.validate_intermediate) return finish(CompilationStatus::success);

    intermediate::instantiation::Instantiator instantiator{};
    intermediate::ast_lowerer lowerer{context, sources, diagnostics, instantiator, intermediate_program};
    const auto intermediate_started = std::chrono::steady_clock::now();
    ++phase_timings.intermediate_passes;
    auto program = lowerer.lower();
    phase_timings.intermediate_lowering = std::chrono::steady_clock::now() - intermediate_started;
    if (request.cancellation.stop_requested()) return finish(CompilationStatus::cancelled);
    if (!program) {
        diagnostics.errors.push_back(program.error());
        return finish(CompilationStatus::diagnostics_error);
    }

    // Distinct ordinary definitions must not acquire different identities merely
    // because the backend assigns each instance a unique suffix.
    std::unordered_map<std::string, const intermediate::Function*> ordinary_definitions;
    const intermediate::NativeMangler ordinary_mangler(*program, interner);
    for (const auto& fn : program->functions) {
        if (fn.external || fn.native_extern || !fn.function_abi.empty() ||
            !fn.template_arguments.empty() || !fn.owner_arguments.empty()) continue;
        auto [it, inserted] = ordinary_definitions.emplace(ordinary_mangler.function(fn), &fn);
        if (!inserted && it->second->declaration.index != fn.declaration.index) {
            core::Error error{core::ErrorCode::SemanticError, fn.span, "multiple definitions of function"};
            error.add_label(it->second->span, "previous definition");
            diagnostics.errors.push_back(std::move(error));
            return finish(CompilationStatus::diagnostics_error);
        }
    }

    // Check native extern signatures semantically, not just by LLVM layout.
    std::unordered_map<std::string, const intermediate::Function*> native_externs;
    const intermediate::NativeMangler mangler(*program, interner);
    for (auto& fn : program->functions) {
        if (!fn.native_extern) continue;
        const auto symbol = mangler.function(fn);
        if (!fn.native_symbol.empty() && fn.native_symbol != symbol) {
            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, fn.span, "CBI native symbol does not match declaration");
            return finish(CompilationStatus::diagnostics_error);
        }
        fn.native_symbol = symbol;
        auto [it, inserted] = native_externs.emplace(fn.native_symbol, &fn);
        if (inserted) continue;
        const auto& prior = *it->second;
        bool compatible = prior.return_type == fn.return_type && prior.parameters.size() == fn.parameters.size();
        if (compatible) for (usize i = 0; i < fn.parameters.size(); ++i)
            compatible &= prior.parameters[i].type == fn.parameters[i].type;
        if (!compatible || (!prior.external && !fn.external)) {
            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, fn.span,
                "incompatible or duplicate native extern: " + fn.native_symbol);
            return finish(CompilationStatus::diagnostics_error);
        }
        if (!fn.external) it->second = &fn;
    }

    // Foreign bindings watch the native inputs during validation as well as
    // publication, so a package replacement invalidates the descriptor.
    if(!search.editor_only && !project->foreign_link.empty()) {
        if(!reader(project->foreign_link)||(!project->foreign_runtime.empty()&&!reader(project->foreign_runtime))) {
            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature,SourceSpan{},"vcpkg native library or runtime file not found");
            return finish(CompilationStatus::diagnostics_error);
        }
        if(!request.artifact) {
            auto checked=frontend::library::build(project->library_name,backend::ArtifactKind::library_interface,
                project->entry,sources,context,*program,project->foreign_link,project->foreign_runtime);
            if(!checked){diagnostics.errors.push_back(checked.error());return finish(CompilationStatus::diagnostics_error);}
        }
    }
    for(const auto& path:project->include_paths)if(std::find(program->native_include_paths.begin(),program->native_include_paths.end(),path)==program->native_include_paths.end())program->native_include_paths.push_back(path);
    for(const auto& file:sources.all())if(file->foreign_source){
        if(request.artifact&&!project->external_frontends_authorized){diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature,SourceSpan{0,0,file->id},"external frontend not authorized; use trust frontends in the live shell");return finish(CompilationStatus::diagnostics_error);}
        program->foreign_sources.push_back({file->canonical_path,file->contents,project->frontends.at(file->canonical_path.extension().string())});
    }
    if (!search.editor_only) for(const auto& link:project->native_links){
        if(!reader(link)){diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature,SourceSpan{},"explicit native link file not found: "+link.string());return finish(CompilationStatus::diagnostics_error);}
        if (std::find(program->native_links.begin(), program->native_links.end(), link) == program->native_links.end())
            program->native_links.push_back(link);
    }
    if (!request.artifact) return finish(CompilationStatus::success);

    auto output = request.output;
    if (output.empty()) {
        output = project->entry;
        switch (*request.artifact) {
        case backend::ArtifactKind::executable:
            output.replace_extension(".exe");
            break;
        case backend::ArtifactKind::object:
            output.replace_extension(".obj");
            break;
        case backend::ArtifactKind::assembly:
            output.replace_extension(".s");
            break;
        case backend::ArtifactKind::llvm_ir:
            output.replace_extension(".ll");
            break;
        case backend::ArtifactKind::bitcode:
            output.replace_extension(".bc");
            break;
        case backend::ArtifactKind::static_library:
#ifdef _WIN32
            output.replace_extension(".lib");
#else
            output.replace_extension(".a");
#endif
            break;
        case backend::ArtifactKind::shared_library:
#ifdef _WIN32
            output.replace_extension(".dll");
#else
            output.replace_extension(".so");
#endif
            break;
        case backend::ArtifactKind::library_interface:output.replace_extension(".cbi");break;
        }
    }


    std::optional<frontend::library::Interface> interface;
    const auto kind=*request.artifact;
    if(frontend::library::is_library(kind)||kind==backend::ArtifactKind::library_interface) {
        auto name=project->library_name.empty()?output.stem().string():project->library_name;
        auto built=frontend::library::build(name,kind,output,sources,context,*program,project->foreign_link,project->foreign_runtime);
        if(!built){diagnostics.errors.push_back(built.error());return finish(CompilationStatus::diagnostics_error);}
        interface=std::move(*built);
        if(kind==backend::ArtifactKind::library_interface) {
            try{
                if(!project->foreign_link.empty()){
                    auto native=reader(project->foreign_link);
                    if(!native)throw std::runtime_error("native link file not found");
                    interface->link_fingerprint=frontend::library::artifact_fingerprint(*native);
                }
                if(!project->foreign_runtime.empty()){
                    auto runtime=reader(project->foreign_runtime);
                    if(!runtime)throw std::runtime_error("native runtime file not found");
                    interface->runtime_fingerprint=frontend::library::artifact_fingerprint(*runtime);
                }
                if(!output.parent_path().empty())std::filesystem::create_directories(output.parent_path());
                frontend::library::write_interface(output,*interface);
                result.artifact=output;
                return finish(CompilationStatus::success);
            }catch(const std::exception& e){diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature,SourceSpan{},e.what());
                return finish(CompilationStatus::diagnostics_error);}
        }
    }

    // Native emission is a non-cancellable commit section in Update 1.
    // The writer lock prevents newer editor revisions from being accepted
    // until it finishes. External disk edits are observed on the next check.
    if (request.cancellation.stop_requested()) return finish(CompilationStatus::cancelled);
    ++phase_timings.backend_passes;
    auto compiled = emitter(*program, output, *request.artifact, interner, phase_timings.backend);
    if (!compiled) {
        diagnostics.errors.push_back(compiled.error());
        return finish(CompilationStatus::diagnostics_error);
    }
    try {
        if(interface) {
            auto link=frontend::library::link_path(output,kind);
            interface->link_fingerprint=frontend::library::file_fingerprint(link);
            if(!interface->runtime_file.empty())interface->runtime_fingerprint=frontend::library::file_fingerprint(output);
            auto descriptor=frontend::library::interface_path(output,interface->name);
            frontend::library::write_interface(descriptor,*interface);
            result.companions.push_back(descriptor);
            if(link!=output)result.companions.push_back(link);
        }
        // Runtime dependencies are deployed alongside executables and shared
        // libraries. Explicit loading is not part of this facility.
        if(kind==backend::ArtifactKind::executable||kind==backend::ArtifactKind::shared_library) {
            std::map<std::filesystem::path,std::filesystem::path> names;
            for(const auto& runtime:program->runtime_libraries) {
                auto destination=output.parent_path()/runtime.filename();
                auto canonical=frontend::SourceFileTable::canonicalize(destination);
                if(canonical==frontend::SourceFileTable::canonicalize(output))
                    throw std::runtime_error("runtime library would overwrite target artifact");
                if(auto known=names.find(canonical);known!=names.end()&&known->second!=runtime)
                    throw std::runtime_error("runtime library filename collision");
                names[canonical]=runtime;
            }
            for(const auto& [destination,runtime]:names){
                if(destination!=runtime)std::filesystem::copy_file(runtime,destination,std::filesystem::copy_options::overwrite_existing);
                if(destination!=output)result.companions.push_back(destination);
            }
        }
    }catch(const std::exception& e){diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature,SourceSpan{},e.what());
        return finish(CompilationStatus::diagnostics_error);}
    result.artifact = output;
    return finish(CompilationStatus::success);
}
} // namespace driver
