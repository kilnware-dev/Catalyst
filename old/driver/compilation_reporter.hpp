#pragma once

#include "compiler/compiler.hpp"
#include "core/diagnostic.hpp"

#include <optional>
#include <ostream>
#include <string_view>

namespace driver {
    struct TimingPolicy {
        bool enabled = true;
    };

    enum class TerminalPreference { automatic, always, never };

    struct DiagnosticPreferences {
        core::DiagnosticFormat format = core::DiagnosticFormat::rich;
        TerminalPreference color = TerminalPreference::automatic;
        TerminalPreference hyperlinks = TerminalPreference::automatic;
        bool ascii = false;
        usize terminal_width = 0;
    };

    class CompilationReporter {
      public:
        CompilationReporter(DiagnosticPreferences preferences, TimingPolicy timing, std::ostream& out, std::ostream& err);

        int report_input_open_failure(const std::filesystem::path& input_path) const;
        int report(const compiler::CompilationResult& result) const;
        void report_total_timing(double milliseconds) const;

      private:
        static void write_timing(std::ostream& out, TimingPolicy timing, std::string_view name, std::optional<double> milliseconds,
                                 std::string_view fallback);
        static void report_compilation_timings(std::ostream& out, const backend::CompilationTimings& timings, backend::ArtifactKind artifact_kind,
                                               TimingPolicy timing);
        static core::DiagnosticOptions resolve_diagnostic_options(const DiagnosticPreferences& preferences);

        core::DiagnosticOptions options_;
        TimingPolicy timing_;
        std::ostream& out_;
        std::ostream& err_;
    };
} // namespace driver
