#include "driver/compilation_reporter.hpp"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <string_view>
#include <system_error>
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

namespace driver {
    namespace {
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

        std::string_view stage_name(compiler::CompilationStage stage) {
            switch (stage) {
            case compiler::CompilationStage::source_loading:
                return "source loading";
            case compiler::CompilationStage::lexing:
                return "lexing";
            case compiler::CompilationStage::parsing:
                return "parsing";
            case compiler::CompilationStage::semantic_analysis:
                return "semantic analysis";
            case compiler::CompilationStage::code_generation:
                return "code generation";
            }
            return "compilation";
        }

        void report_timing(std::ostream& out, TimingPolicy timing, std::string_view name,
                           std::optional<double> milliseconds, std::string_view fallback) {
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

        void report_compilation_timings(std::ostream& out, const backend::CompilationTimings& timings,
                                        bool bitcode_output, TimingPolicy timing) {
            report_timing(out, timing, "LLVM initialization", timings.llvm_initialization_ms, "not reached");
            report_timing(out, timing, "LLVM IR generation", timings.llvm_ir_generation_ms, "not reached");
            report_timing(out, timing, "LLVM module verification", timings.llvm_module_verification_ms, "not reached");
            report_timing(out, timing, "LLVM bitcode round trip", timings.llvm_bitcode_round_trip_ms, "not reached");
            report_timing(out, timing, "Bitcode file emission", timings.bitcode_file_emission_ms,
                          bitcode_output ? "not reached" : "not applicable");
            report_timing(out, timing, "LLVM optimization passes", timings.llvm_optimization_passes_ms,
                          "not configured (no LLVM IR optimization pipeline)");
            report_timing(out, timing, "LLVM machine-code pipeline setup", timings.llvm_codegen_pipeline_setup_ms,
                          bitcode_output ? "not applicable for bitcode output" : "not reached");
            report_timing(out, timing, "LLVM machine code generation", timings.llvm_machine_code_generation_ms,
                          bitcode_output ? "not applicable for bitcode output" : "not reached");
            if (timing.enabled && timings.llvm_machine_code_generation_ms && timings.llvm_defined_function_count != 0) {
                const double average = *timings.llvm_machine_code_generation_ms /
                                       static_cast<double>(timings.llvm_defined_function_count);
                out << "[timing] LLVM machine code generation average per defined function: " << std::fixed
                    << std::setprecision(2) << average << " ms across " << timings.llvm_defined_function_count
                    << " functions (module-level overhead included)\n";
            }
            report_timing(out, timing, "Object file emission", timings.object_file_emission_ms,
                          bitcode_output ? "not applicable for bitcode output" : "not reached");
            const std::string_view linker_startup_fallback =
                !timings.linking_requested
                    ? "not applicable"
                    : (timings.linker_runs_in_process ? "not applicable (LLD runs in-process)" : "not reached");
            report_timing(out, timing, "Linker process startup", timings.linker_process_startup_ms,
                          linker_startup_fallback);
            report_timing(out, timing, "Linking itself", timings.linking_ms,
                          timings.linking_requested ? "not reached" : "not applicable");
        }

        core::DiagnosticOptions resolve_diagnostic_options(const DiagnosticPreferences& preferences) {
            core::DiagnosticOptions options;
            options.format = preferences.format;
            options.unicode = !preferences.ascii && preferences.format != core::DiagnosticFormat::plain;

            const bool terminal = stderr_is_terminal();
            const char* terminal_kind = std::getenv("TERM");
            const bool automatic_color = terminal && std::getenv("NO_COLOR") == nullptr &&
                                         (!terminal_kind || std::string_view(terminal_kind) != "dumb");
            switch (preferences.color) {
            case DiagnosticColorMode::automatic:
                options.color = preferences.format == core::DiagnosticFormat::plain ? false : automatic_color;
                break;
            case DiagnosticColorMode::always:
                options.color = true;
                break;
            case DiagnosticColorMode::never:
                options.color = false;
                break;
            }
            if (options.color) {
#if defined(_WIN32)
                options.color_depth = core::DiagnosticColorDepth::truecolor;
#else
                const char* color_term = std::getenv("COLORTERM");
                const char* term = std::getenv("TERM");
                if (color_term && (std::string_view(color_term) == "truecolor" ||
                                   std::string_view(color_term) == "24bit")) {
                    options.color_depth = core::DiagnosticColorDepth::truecolor;
                } else if (term && std::string_view(term).find("256color") != std::string_view::npos) {
                    options.color_depth = core::DiagnosticColorDepth::ansi256;
                } else {
                    options.color_depth = core::DiagnosticColorDepth::ansi16;
                }
#endif
            }

            const char* terminal_emulator = std::getenv("WT_SESSION");
            const char* vte_version = std::getenv("VTE_VERSION");
            const bool automatic_hyperlinks = terminal && (terminal_emulator || vte_version);
            switch (preferences.hyperlinks) {
            case DiagnosticHyperlinkMode::automatic:
                options.hyperlinks = automatic_hyperlinks;
                break;
            case DiagnosticHyperlinkMode::always:
                options.hyperlinks = true;
                break;
            case DiagnosticHyperlinkMode::never:
                options.hyperlinks = false;
                break;
            }

            options.terminal_width = preferences.terminal_width == 0 ? terminal_width() : preferences.terminal_width;
#if defined(_WIN32)
            if ((options.color || options.hyperlinks) && terminal) {
                const HANDLE stderr_handle = GetStdHandle(STD_ERROR_HANDLE);
                DWORD mode = 0;
                if (!GetConsoleMode(stderr_handle, &mode) ||
                    !SetConsoleMode(stderr_handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
                    options.color = false;
                    options.hyperlinks = false;
                }
            }
#endif
            return options;
        }
    } // namespace

    CompilationReporter::CompilationReporter(DiagnosticPreferences preferences, TimingPolicy timing, std::ostream& out,
                                             std::ostream& err)
        : options_(resolve_diagnostic_options(preferences)), timing_(timing), out_(out), err_(err) {}

    int CompilationReporter::report_input_open_failure(const std::filesystem::path& input_path) const {
        const std::string message = "Could not open source file: " + frontend::source_path_to_utf8(input_path);
        if (options_.format == core::DiagnosticFormat::json) {
            core::DiagnosticOptions options = options_;
            options.failure_message = message;
            const std::string filename = frontend::source_path_to_utf8(std::filesystem::absolute(input_path));
            core::render_diagnostics({}, filename, {}, out_, options);
        } else {
            err_ << message << '\n';
        }
        return 1;
    }

    int CompilationReporter::report(const compiler::CompilationResult& result) const {
        core::Diagnostics json_diagnostics;
        const bool json_mode = options_.format == core::DiagnosticFormat::json;
        const std::string fallback_filename = frontend::source_path_to_utf8(std::filesystem::absolute(result.input_path));
        const std::string& source_filename = result.source_filename.empty() ? fallback_filename : result.source_filename;
        const frontend::SourceFileTable& source_files = result.storage->source_files;

        const auto append_diagnostics = [&](const core::Diagnostics& diagnostics) {
            json_diagnostics.errors.insert(json_diagnostics.errors.end(), diagnostics.errors.begin(),
                                           diagnostics.errors.end());
            json_diagnostics.warnings.insert(json_diagnostics.warnings.end(), diagnostics.warnings.begin(),
                                             diagnostics.warnings.end());
        };
        const auto render_json = [&](const core::Diagnostics& diagnostics, std::string_view failure_message = {}) {
            core::DiagnosticOptions options = options_;
            options.failure_message = failure_message;
            if (source_files.all().empty()) {
                core::render_diagnostics({}, source_filename, diagnostics, out_, options);
            } else {
                frontend::render_source_diagnostics(source_files, diagnostics, out_, options);
            }
        };
        const auto render_failure = [&](const compiler::CompilationFailure& failure) {
            const std::string message = failure.kind == compiler::CompilationFailureKind::backend
                                            ? failure.message
                                            : "compiler failure during " + std::string(stage_name(failure.stage)) + ": " +
                                                  failure.message;
            if (json_mode) {
                render_json(json_diagnostics, message);
            } else {
                err_ << "error: " << message << '\n';
            }
        };

        if (result.failure && !result.source_diagnostics_ready()) {
            if (result.backend_was_attempted()) {
                report_compilation_timings(err_, result.backend_timings,
                                           result.artifact_kind == compiler::ArtifactKind::bitcode, timing_);
            }
            render_failure(*result.failure);
            return 1;
        }

        if (result.source_diagnostics_ready()) {
            if (json_mode) {
                append_diagnostics(result.source_diagnostics);
            } else if (result.source_diagnostics.has_errors() || result.source_diagnostics.has_warnings()) {
                frontend::render_source_diagnostics(source_files, result.source_diagnostics, err_, options_);
            }
        }
        if (result.source_diagnostics.has_errors()) {
            if (json_mode) {
                render_json(json_diagnostics);
            }
            return 1;
        }

        if (result.failure && !result.semantic_diagnostics_ready()) {
            render_failure(*result.failure);
            return 1;
        }

        if (result.semantic_diagnostics_ready()) {
            if (json_mode) {
                append_diagnostics(result.semantic_diagnostics);
            } else if (result.semantic_diagnostics.has_errors() || result.semantic_diagnostics.has_warnings()) {
                frontend::render_source_diagnostics(source_files, result.semantic_diagnostics, err_, options_);
            }
        }
        if (result.semantic_diagnostics.has_errors()) {
            if (json_mode) {
                render_json(json_diagnostics);
            }
            return 1;
        }

        if (result.backend_was_attempted()) {
            report_compilation_timings(err_, result.backend_timings,
                                       result.artifact_kind == compiler::ArtifactKind::bitcode, timing_);
        }
        if (result.failure) {
            render_failure(*result.failure);
            return 1;
        }
        if (!result.succeeded()) {
            render_failure({compiler::CompilationFailureKind::exception, compiler::CompilationStage::code_generation,
                            "compilation ended before producing an artifact"});
            return 1;
        }

        if (json_mode) {
            render_json(json_diagnostics);
        } else {
            out_ << "Wrote " << frontend::source_path_to_utf8(result.output_path) << '\n';
        }
        return 0;
    }
} // namespace driver
