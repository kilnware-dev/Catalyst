#include "driver/command_line.hpp"

#include "compiler/compiler.hpp"
#include "core/named_value.hpp"
#include "core/scoped_timer.hpp"
#include "driver/compilation_reporter.hpp"

#include <CLI/CLI.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace driver {
    namespace detail {
        constexpr std::array artifact_choices = {
            core::NamedValue<backend::ArtifactKind>{"executable", backend::ArtifactKind::executable},
            core::NamedValue<backend::ArtifactKind>{"object", backend::ArtifactKind::object},
            core::NamedValue<backend::ArtifactKind>{"assembly", backend::ArtifactKind::assembly},
            core::NamedValue<backend::ArtifactKind>{"llvm-ir", backend::ArtifactKind::llvm_ir},
            core::NamedValue<backend::ArtifactKind>{"bitcode", backend::ArtifactKind::bitcode},
        };

        constexpr std::array diagnostic_format_choices = {
            core::NamedValue<core::DiagnosticFormat>{"rich", core::DiagnosticFormat::rich},
            core::NamedValue<core::DiagnosticFormat>{"compact", core::DiagnosticFormat::compact},
            core::NamedValue<core::DiagnosticFormat>{"plain", core::DiagnosticFormat::plain},
            core::NamedValue<core::DiagnosticFormat>{"json", core::DiagnosticFormat::json},
        };

        constexpr std::array terminal_preference_choices = {
            core::NamedValue<TerminalPreference>{"auto", TerminalPreference::automatic},
            core::NamedValue<TerminalPreference>{"always", TerminalPreference::always},
            core::NamedValue<TerminalPreference>{"never", TerminalPreference::never},
        };

        std::filesystem::path default_output_path(const std::filesystem::path& input_path) {
            std::filesystem::path output_path = input_path;
            output_path.replace_extension();
            return output_path;
        }
    } // namespace detail

    int run_command_line(int argc, char** argv) {
#if defined(_WIN32)
        SetConsoleOutputCP(CP_UTF8);
#endif
        std::string input_argument;
        std::string output_argument;
        std::vector<std::string> source_path_arguments;
        std::vector<std::filesystem::path> source_paths;
        std::string artifact_name = "executable";
        std::string diagnostics_name = "rich";
        std::string color_name = "auto";
        std::string hyperlinks_name = "auto";
        bool diagnostics_ascii = false;
        usize requested_width = 0;

        CLI::App app{"Catalyst compiler for Cinnabar"};
        app.set_help_flag("-h,--help", "Print this help message and exit");
        app.add_option("source", input_argument, "Cinnabar source file")->required();
        app.add_option("-o,--output", output_argument, "Output artifact path");
        app.add_option("--emit", artifact_name, "Artifact type: executable, object, assembly, llvm-ir, or bitcode")
            ->check(CLI::IsMember(core::named_value_names(detail::artifact_choices)))
            ->default_val("executable");
        app.add_option("-I,--source-path", source_path_arguments, "Add a directory searched by quoted include and import paths");
        app.add_option("--diagnostics", diagnostics_name, "Diagnostic format")
            ->check(CLI::IsMember(core::named_value_names(detail::diagnostic_format_choices)))
            ->default_val("rich");
        app.add_option("--diagnostics-color", color_name, "Diagnostic color: auto, always, or never")
            ->check(CLI::IsMember(core::named_value_names(detail::terminal_preference_choices)))
            ->default_val("auto");
        app.add_option("--diagnostics-hyperlinks", hyperlinks_name, "Diagnostic hyperlinks: auto, always, or never")
            ->check(CLI::IsMember(core::named_value_names(detail::terminal_preference_choices)))
            ->default_val("auto");
        app.add_flag("--diagnostics-ascii", diagnostics_ascii, "Use ASCII diagnostic symbols");
        app.add_option("--diagnostics-width", requested_width, "Diagnostic rendering width in columns")->check(CLI::Range(1, 10000));
        app.footer("Color and hyperlinks default to automatic terminal detection.");
        try {
            app.parse(argc, argv);
        } catch (const CLI::ParseError& error) {
            return app.exit(error);
        }

        const std::optional<backend::ArtifactKind> artifact = core::find_named_value(detail::artifact_choices, artifact_name);
        const std::optional<core::DiagnosticFormat> diagnostic_format = core::find_named_value(detail::diagnostic_format_choices, diagnostics_name);
        const std::optional<TerminalPreference> color = core::find_named_value(detail::terminal_preference_choices, color_name);
        const std::optional<TerminalPreference> hyperlinks = core::find_named_value(detail::terminal_preference_choices, hyperlinks_name);
        if (!artifact) {
            std::cerr << "error: invalid value '" << artifact_name << "' for --emit\n";
            return 2;
        }
        if (!diagnostic_format) {
            std::cerr << "error: invalid value '" << diagnostics_name << "' for --diagnostics\n";
            return 2;
        }
        if (!color) {
            std::cerr << "error: invalid value '" << color_name << "' for --diagnostics-color\n";
            return 2;
        }
        if (!hyperlinks) {
            std::cerr << "error: invalid value '" << hyperlinks_name << "' for --diagnostics-hyperlinks\n";
            return 2;
        }
        const std::filesystem::path input_path = std::filesystem::u8path(input_argument);
        const std::filesystem::path output_path =
            output_argument.empty() ? detail::default_output_path(input_path) : std::filesystem::u8path(output_argument);

        source_paths.reserve(source_path_arguments.size());
        for (const std::string& path : source_path_arguments) {
            std::filesystem::path resolved = std::filesystem::u8path(path);
            if (resolved.is_relative()) {
                resolved = std::filesystem::absolute(resolved);
            }
            source_paths.push_back(std::move(resolved));
        }

        DiagnosticPreferences diagnostic_preferences;
        diagnostic_preferences.format = *diagnostic_format;
        diagnostic_preferences.color = *color;
        diagnostic_preferences.hyperlinks = *hyperlinks;
        diagnostic_preferences.ascii = diagnostics_ascii;
        diagnostic_preferences.terminal_width = requested_width;
        const TimingPolicy timing{*diagnostic_format != core::DiagnosticFormat::json};
        CompilationReporter reporter{diagnostic_preferences, timing, std::cout, std::cerr};

        std::ifstream input{input_path, std::ios::binary};
        if (!input) {
            return reporter.report_input_open_failure(input_path);
        }

        double total_milliseconds = 0.0;
        const compiler::CompilationResult result = [&] {
            core::ScopedTimer total_timer{total_milliseconds};
            compiler::CompilationRequest request{input_path, output_path, std::move(source_paths), *artifact, input};
            return compiler::compile(std::move(request));
        }();
        const int exit_code = reporter.report(result);
        reporter.report_total_timing(total_milliseconds);
        return exit_code;
    }
} // namespace driver
