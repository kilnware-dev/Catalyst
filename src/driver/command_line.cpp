#include "driver/command_line.hpp"
#include "core/diagnostic.hpp"
#include "frontend/ast/builder.hpp"
#include "frontend/ast/grammar.hpp"
#include "frontend/grammar/language.hpp"
#include "frontend/parser/parser.hpp"
#include "frontend/source.hpp"
#include "frontend/source_registration.hpp"
#include "intermediate/instantiation/instantiator.hpp"
#include "intermediate/ast_lowerer.hpp"

#include <CLI/CLI.hpp>
#include <magic_enum/magic_enum.hpp>

#include <iostream>
#include <algorithm>
#include <chrono>
#include <map>
#include <string>
#include <type_traits>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#if defined(_WIN32)
#include <Windows.h>
#endif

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
#if defined(CATALYST_PARSER_PROFILE)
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
}

template <typename Enum>
std::map<std::string, Enum> enum_choices() {
    std::map<std::string, Enum> result;

    for (const auto& [value, name] : magic_enum::enum_entries<Enum>()) {
        std::string spelling{name};
        std::replace(spelling.begin(), spelling.end(), '_', '-');
        result.emplace(std::move(spelling), value);
    }

    if constexpr (std::is_same_v<Enum, terminal_preference>) {
        result.emplace("auto", terminal_preference::automatic);
    }

    return result;
}

int run_command_line(int argc, char* argv[]) {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
#endif
    CLI::App app{"Catalyst Cinnabar compiler"};
    core::DiagnosticFormat format = core::DiagnosticFormat::rich;
    backend::ArtifactKind artifact = backend::ArtifactKind::executable;
    terminal_preference color = terminal_preference::always;
    terminal_preference hyperlinks = terminal_preference::automatic;
    bool ascii = false;
    bool check_only = false;
    usize width = 0;
    std::filesystem::path input;
    std::filesystem::path output;
    const auto compilation_started = std::chrono::steady_clock::now();

    const auto formats = enum_choices<core::DiagnosticFormat>();
    const auto artifacts = enum_choices<backend::ArtifactKind>();
    const auto preferences = enum_choices<terminal_preference>();

    app.add_option("--diagnostics", format, "Diagnostic format")
        ->transform(CLI::CheckedTransformer(formats));
    app.add_option("--emit", artifact, "Output artifact type")
        ->transform(CLI::CheckedTransformer(artifacts));
    app.add_option("-o,--output", output, "Output file path");
    app.add_option("--diagnostics-color", color, "Diagnostic color")
        ->transform(CLI::CheckedTransformer(preferences));
    app.add_option("--diagnostics-hyperlinks", hyperlinks, "Diagnostic hyperlinks")
        ->transform(CLI::CheckedTransformer(preferences));
    app.add_flag("--diagnostics-ascii", ascii, "Use ASCII diagnostic symbols");
    app.add_flag("--check", check_only, "Parse and build the Cinnabar AST without producing an artifact");
    app.add_option("--diagnostics-width", width, "Diagnostic width in columns")
        ->check(CLI::Range(1, 10000));
    app.add_option("input", input, "Cinnabar source file")->required();

    try {
        app.parse(argc, argv);
    } catch (const CLI::ParseError& error) {
        return app.exit(error);
    }

#if defined(_WIN32)
    const HANDLE diagnostic_handle = GetStdHandle(STD_ERROR_HANDLE);
    DWORD console_mode{};
    const bool is_console = GetConsoleMode(diagnostic_handle, &console_mode) != 0;
    bool color_enabled = color == terminal_preference::always || (color == terminal_preference::automatic && is_console);
    if (color_enabled && is_console && (console_mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0) {
        color_enabled = SetConsoleMode(diagnostic_handle, console_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
    }
#else
    const bool color_enabled = color == terminal_preference::always;
#endif

    std::ifstream source_stream(input, std::ios::binary);
    if (!source_stream) {
        std::cerr << "Catalyst: cannot open source file '" << input.string() << "'\n";
        return 2;
    }
    const auto input_read_started = std::chrono::steady_clock::now();
    const std::string source{std::istreambuf_iterator<char>(source_stream), std::istreambuf_iterator<char>()};
    CompilationPhaseTimings phase_timings{};
    phase_timings.input_read = std::chrono::steady_clock::now() - input_read_started;

    IdentifierTable identifiers{};
    const auto builtin_registration_started = std::chrono::steady_clock::now();
    intermediate::Program intermediate_program{identifiers};
    phase_timings.builtin_registration = std::chrono::steady_clock::now() - builtin_registration_started;
    frontend::SourceFileTable sources{identifiers};
    frontend::SourceFile::ID source_id;
    try {
        const auto lexing_started = std::chrono::steady_clock::now();
        source_id = sources.add(input, source);
        phase_timings.lexing += std::chrono::steady_clock::now() - lexing_started;
    } catch (const std::filesystem::filesystem_error& error) {
        std::cerr << "Catalyst: " << error.what() << '\n';
        return 2;
    }
    core::Diagnostics diagnostics;
    const auto print_timings = [&](const CompilationPhaseTimings& timings) {
        std::ostream& output_stream = format == core::DiagnosticFormat::json ? std::cerr : std::cout;
        timings.print(output_stream);
    };
    core::DiagnosticOptions diagnostic_options;
    diagnostic_options.format = format;
    diagnostic_options.color_depth = color_enabled ? core::DiagnosticColorDepth::ansi16 : core::DiagnosticColorDepth::none;
    diagnostic_options.hyperlinks = hyperlinks == terminal_preference::always;
    diagnostic_options.unicode = !ascii;
    diagnostic_options.terminal_width = width;
    const auto emit_diagnostics = [&](const core::Diagnostics& reported) {
        std::ostream& output_stream = format == core::DiagnosticFormat::json ? std::cout : std::cerr;
        output_stream << frontend::render_source_diagnostics(sources, reported, diagnostic_options);
    };

    const auto registration_started = std::chrono::steady_clock::now();
    frontend::register_source_closure(sources, source_id, std::span<const std::filesystem::path>{}, diagnostics);
    phase_timings.source_registration = std::chrono::steady_clock::now() - registration_started;
    if (diagnostics.has_errors()) {
        phase_timings.total = std::chrono::steady_clock::now() - compilation_started;
        print_timings(phase_timings);
        emit_diagnostics(diagnostics);
        return 1;
    }
    const auto grammar_setup_started = std::chrono::steady_clock::now();
    const frontend::grammar::Grammar grammar = frontend::ast::make_grammar();
    const frontend::parser parser{grammar};
    phase_timings.grammar_setup = std::chrono::steady_clock::now() - grammar_setup_started;

    frontend::ast::ast_context context;
    frontend::ast::ast_builder builder(context, sources, diagnostics);
    for (const auto& file_entry : sources.all()) {
        const frontend::SourceFile& source_file = *file_entry;
        const auto parsing_started = std::chrono::steady_clock::now();
        auto parsed = parser.parse_complete(frontend::grammar::language_rules::translation_unit(), source_file.tokens);
        phase_timings.parsing += std::chrono::steady_clock::now() - parsing_started;
        phase_timings.parser_statistics.tokens += parsed.statistics.tokens;
        phase_timings.parser_statistics.descriptors_created += parsed.statistics.descriptors_created;
        phase_timings.parser_statistics.descriptors_processed += parsed.statistics.descriptors_processed;
        phase_timings.parser_statistics.gss_nodes += parsed.statistics.gss_nodes;
        phase_timings.parser_statistics.sppf_nodes += parsed.statistics.sppf_nodes;
#if defined(CATALYST_PARSER_PROFILE)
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
                    std::string name{magic_enum::enum_name(expected)};
                    bool quote_name = true;
                    switch (expected) {
                    case frontend::Token::Kind::punc_lparen: name = "("; break;
                    case frontend::Token::Kind::punc_rparen: name = ")"; break;
                    case frontend::Token::Kind::punc_lbrace: name = "{"; break;
                    case frontend::Token::Kind::punc_rbrace: name = "}"; break;
                    case frontend::Token::Kind::punc_lbracket: name = "["; break;
                    case frontend::Token::Kind::punc_rbracket: name = "]"; break;
                    case frontend::Token::Kind::punc_semicolon: name = ";"; break;
                    case frontend::Token::Kind::punc_comma: name = ","; break;
                    case frontend::Token::Kind::punc_star: name = "*"; break;
                    case frontend::Token::Kind::punc_arrow: name = "->"; break;
                    case frontend::Token::Kind::punc_equal: name = "="; break;
                    case frontend::Token::Kind::end_of_file: name = "end of file"; quote_name = false; break;
                    default: break;
                    }
                    if (name != "(" && name != ")" && name != "{" && name != "}" && name != "[" && name != "]" &&
                        name != ";" && name != "," && name != "*" && name != "->" && name != "=") {
                    if (name.starts_with("kw_")) {
                        name.erase(0, 3);
                    }
                    else if (name.starts_with("punc_")) {
                        name.erase(0, 5);
                    }
                    else if (name == "end_of_file") {
                        name = "end of file";
                    }
                    std::replace(name.begin(), name.end(), '_', ' ');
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
        const auto ast_started = std::chrono::steady_clock::now();
        auto built = builder.build(grammar, parsed.forest, parsed.roots.front(), source_file.id);
        phase_timings.ast_construction += std::chrono::steady_clock::now() - ast_started;
        if (!built) {
            diagnostics.errors.push_back(built.error());
        }
    }
    if (diagnostics.has_errors()) {
        phase_timings.total = std::chrono::steady_clock::now() - compilation_started;
        print_timings(phase_timings);
        emit_diagnostics(diagnostics);
        return 1;
    }
    if (check_only) {
        phase_timings.total = std::chrono::steady_clock::now() - compilation_started;
        print_timings(phase_timings);
        return 0;
    }


    intermediate::instantiation::Instantiator instantiator{};
    intermediate::ast_lowerer lowerer{context, sources, diagnostics, instantiator, intermediate_program};
    const auto intermediate_started = std::chrono::steady_clock::now();
    auto program = lowerer.lower();
    phase_timings.intermediate_lowering = std::chrono::steady_clock::now() - intermediate_started;
    if (!program) {
        diagnostics.errors.push_back(program.error());
        phase_timings.total = std::chrono::steady_clock::now() - compilation_started;
        print_timings(phase_timings);
        emit_diagnostics(diagnostics);
        return 1;
    }

    if (output.empty()) {
        output = input;
        switch (artifact) {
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
        }
    }

    auto compiled = backend::compile(*program, output, artifact, identifiers, phase_timings.backend);
    if (!compiled) {
        diagnostics.errors.push_back(compiled.error());
        phase_timings.total = std::chrono::steady_clock::now() - compilation_started;
        print_timings(phase_timings);
        emit_diagnostics(diagnostics);
        return 1;
    }

    phase_timings.total = std::chrono::steady_clock::now() - compilation_started;
    print_timings(phase_timings);

    return 0;
}
