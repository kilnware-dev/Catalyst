#include "compiler/compiler.hpp"
#include "driver/compilation_reporter.hpp"

#include <CLI/CLI.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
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

    std::string_view timing_stage_name(compiler::TimedStage stage) {
        switch (stage) {
        case compiler::TimedStage::source_loading:
            return "source loading";
        case compiler::TimedStage::lexing:
            return "lexing";
        case compiler::TimedStage::source_registration_and_parsing:
            return "source registration and parsing";
        case compiler::TimedStage::semantic_analysis:
            return "semantic analysis";
        case compiler::TimedStage::backend_total:
            return "backend total";
        }
        return "compilation";
    }

    void report_stage_timing(compiler::TimingEvent event) {
        std::cerr << "[timing] " << timing_stage_name(event.stage) << ": " << std::fixed << std::setprecision(2)
                  << event.milliseconds << " ms\n";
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
    compiler::TimingSink timing_sink;
    if (timing.enabled) {
        timing_sink = report_stage_timing;
    }

    if (!has_output_path) {
        output_path = input_path;
#if defined(_WIN32)
        output_path.replace_extension(".exe");
#else
        output_path.replace_extension();
#endif
    }

    driver::CompilationReporter reporter(diagnostic_preferences, timing, std::cout, std::cerr);
    std::ifstream input(input_path, std::ios::binary);
    if (!input) {
        return reporter.report_input_open_failure(input_path);
    }

    StageTimer total_timer(timing, std::cerr, "total");
    compiler::CompilationRequest request{input_path, output_path, std::move(source_paths), input,
                                         std::move(timing_sink)};
    const compiler::CompilationResult result = compiler::compile(std::move(request));
    return reporter.report(result);
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    return run_compiler(argc, argv);
}
#else
int main(int argc, char** argv) { return run_compiler(argc, argv); }
#endif
