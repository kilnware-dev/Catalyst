#include "driver/compilation_reporter.hpp"

#include "core/terminal.hpp"

#include <iomanip>
#include <string_view>
#include <vector>

namespace driver {
    void CompilationReporter::write_timing(std::ostream& out, TimingPolicy timing, std::string_view name, std::optional<double> milliseconds,
                                           std::string_view fallback) {
        if (!timing.enabled) {
            return;
        }
        out << "[timing] " << name << ": ";
        if (milliseconds) {
            out << std::fixed << std::setprecision(2) << *milliseconds << " ms\n";
        } else {
            out << fallback << '\n';
        }
    }

    void CompilationReporter::report_compilation_timings(std::ostream& out, const backend::CompilationTimings& timings,
                                                         backend::ArtifactKind artifact_kind, TimingPolicy timing) {
        const bool bitcode_output = artifact_kind == backend::ArtifactKind::bitcode;
        const bool llvm_ir_output = artifact_kind == backend::ArtifactKind::llvm_ir;
        const bool native_output = artifact_kind == backend::ArtifactKind::object || artifact_kind == backend::ArtifactKind::assembly ||
                                   artifact_kind == backend::ArtifactKind::executable;
        const bool linking_requested = artifact_kind == backend::ArtifactKind::executable;
        write_timing(out, timing, "LLVM initialization", timings.llvm_initialization_ms, "not reached");
        write_timing(out, timing, "LLVM IR generation", timings.llvm_ir_generation_ms, "not reached");
        write_timing(out, timing, "LLVM module verification", timings.llvm_module_verification_ms, "not reached");
        write_timing(out, timing, "LLVM bitcode round trip", timings.llvm_bitcode_round_trip_ms,
                     llvm_ir_output ? "not applicable for LLVM IR output" : "not reached");
        write_timing(out, timing, "Bitcode file emission", timings.bitcode_file_emission_ms, bitcode_output ? "not reached" : "not applicable");
        write_timing(out, timing, "LLVM optimization passes", timings.llvm_optimization_passes_ms,
                     "not configured (no LLVM IR optimization pipeline)");
        write_timing(out, timing, "LLVM machine-code pipeline setup", timings.llvm_codegen_pipeline_setup_ms,
                     native_output ? "not reached" : "not applicable for this output type");
        write_timing(out, timing, "LLVM machine code generation", timings.llvm_machine_code_generation_ms,
                     native_output ? "not reached" : "not applicable for this output type");
        if (timing.enabled && timings.llvm_machine_code_generation_ms && timings.llvm_defined_function_count != 0) {
            const double average = *timings.llvm_machine_code_generation_ms / static_cast<double>(timings.llvm_defined_function_count);
            out << "[timing] LLVM machine code generation average per defined function: " << std::fixed << std::setprecision(2) << average
                << " ms across " << timings.llvm_defined_function_count << " functions (module-level overhead included)\n";
        }
        write_timing(out, timing, "Native artifact emission", timings.native_artifact_emission_ms,
                     native_output ? "not reached" : "not applicable for this output type");
        const std::string_view linker_startup_fallback =
            !linking_requested ? "not applicable" : (timings.linker_runs_in_process ? "not applicable (LLD runs in-process)" : "not reached");
        write_timing(out, timing, "Linker process startup", timings.linker_process_startup_ms, linker_startup_fallback);
        write_timing(out, timing, "Linking itself", timings.linking_ms, linking_requested ? "not reached" : "not applicable");
    }

    core::DiagnosticOptions CompilationReporter::resolve_diagnostic_options(const DiagnosticPreferences& preferences) {
        core::DiagnosticOptions options;
        options.format = preferences.format;
        options.unicode = !preferences.ascii && preferences.format != core::DiagnosticFormat::plain;

        const core::TerminalCapabilities terminal = core::standard_error_terminal_capabilities();
        const bool automatic_color = terminal.standard_error_is_terminal && !terminal.color_disabled && !terminal.terminal_is_dumb;
        const bool color_enabled =
            preferences.color == TerminalPreference::always ||
            (preferences.color == TerminalPreference::automatic && preferences.format != core::DiagnosticFormat::plain && automatic_color);
        if (color_enabled) {
#if defined(_WIN32)
            options.color_depth = core::DiagnosticColorDepth::truecolor;
#else
            if (terminal.supports_truecolor) {
                options.color_depth = core::DiagnosticColorDepth::truecolor;
            } else if (terminal.supports_ansi256) {
                options.color_depth = core::DiagnosticColorDepth::ansi256;
            } else {
                options.color_depth = core::DiagnosticColorDepth::ansi16;
            }
#endif
        }

        const bool automatic_hyperlinks = terminal.standard_error_is_terminal && terminal.supports_hyperlinks;
        options.hyperlinks =
            preferences.hyperlinks == TerminalPreference::always || (preferences.hyperlinks == TerminalPreference::automatic && automatic_hyperlinks);

        options.terminal_width = preferences.terminal_width == 0 ? terminal.standard_error_width : preferences.terminal_width;
#if defined(_WIN32)
        if ((options.color_depth != core::DiagnosticColorDepth::none || options.hyperlinks) && terminal.standard_error_is_terminal) {
            if (!core::enable_standard_error_virtual_terminal_processing()) {
                options.color_depth = core::DiagnosticColorDepth::none;
                options.hyperlinks = false;
            }
        }
#endif
        return options;
    }

    CompilationReporter::CompilationReporter(DiagnosticPreferences preferences, TimingPolicy timing, std::ostream& out, std::ostream& err)
        : options_(resolve_diagnostic_options(preferences)), timing_(timing), out_(out), err_(err) {}

    void CompilationReporter::report_total_timing(double milliseconds) const {
        if (timing_.enabled) {
            write_timing(err_, timing_, "total", milliseconds, "not reached");
        }
    }

    int CompilationReporter::report_input_open_failure(const std::filesystem::path& input_path) const {
        const std::string message = "Could not open source file: " + frontend::source_path_to_utf8(input_path);
        if (options_.format == core::DiagnosticFormat::json) {
            core::DiagnosticOptions options = options_;
            options.failure_message = message;
            const std::string filename = frontend::source_path_to_utf8(std::filesystem::absolute(input_path));
            out_ << core::render_diagnostics({}, filename, {}, options);
        } else {
            err_ << message << '\n';
        }
        return 1;
    }

    int CompilationReporter::report(const compiler::CompilationResult& result) const {
        const bool json_mode = options_.format == core::DiagnosticFormat::json;
        const auto* success = std::get_if<compiler::CompilationSuccess>(&result);
        const compiler::CompilationContext& context = success ? *success->context : *std::get<compiler::CompilationFailureResult>(result).context;
        const frontend::SourceFileTable& source_files = context.storage.source_files;
        const std::string fallback_filename = frontend::source_path_to_utf8(std::filesystem::absolute(context.input_path));
        const std::string& source_filename = context.source_filename.empty() ? fallback_filename : context.source_filename;

        for (usize index = 0; index < context.report.timing_observation_count; ++index) {
            const compiler::TimingObservation& observation = context.report.timing_observations[index];
            write_timing(err_, timing_, observation.name, observation.milliseconds, "not reached");
        }

        core::Diagnostics json_diagnostics;
        for (const compiler::PhaseReport& phase : context.report.phases) {
            if (phase.name == "code generation") {
                report_compilation_timings(err_, phase.backend_timings, context.artifact_kind, timing_);
            }
            if (json_mode) {
                json_diagnostics.errors.insert(json_diagnostics.errors.end(), phase.diagnostics.errors.begin(), phase.diagnostics.errors.end());
                json_diagnostics.warnings.insert(json_diagnostics.warnings.end(), phase.diagnostics.warnings.begin(),
                                                 phase.diagnostics.warnings.end());
                json_diagnostics.information.insert(json_diagnostics.information.end(), phase.diagnostics.information.begin(),
                                                    phase.diagnostics.information.end());
            } else if (phase.diagnostics.has_errors() || phase.diagnostics.has_warnings() || phase.diagnostics.has_information()) {
                err_ << frontend::render_source_diagnostics(source_files, phase.diagnostics, options_);
            }
        }

        const auto render_json = [&](std::string_view failure_message = {}) {
            core::DiagnosticOptions options = options_;
            options.failure_message = failure_message;
            if (source_files.all().empty()) {
                out_ << core::render_diagnostics({}, source_filename, json_diagnostics, options);
            } else {
                out_ << frontend::render_source_diagnostics(source_files, json_diagnostics, options);
            }
        };

        const auto* failure = success ? nullptr : &std::get<compiler::CompilationFailureResult>(result);
        if (failure != nullptr) {
            std::string message;
            if (failure->failure) {
                const compiler::CompilationFailure& detail = *failure->failure;
                message = detail.kind == compiler::CompilationFailureKind::backend
                              ? detail.message
                              : "compiler failure during " + std::string(detail.phase) + ": " + detail.message;
            } else if (!context.report.phases.empty()) {
                message = "compilation stopped during " + std::string(context.report.phases.back().name);
            }
            if (json_mode) {
                render_json(message);
            } else if (!message.empty()) {
                err_ << "error: " << message << '\n';
            }
            return 1;
        }

        if (json_mode) {
            render_json();
        } else {
            out_ << "Wrote " << frontend::source_path_to_utf8(success->artifact.path) << '\n';
        }
        return 0;
    }
} // namespace driver
