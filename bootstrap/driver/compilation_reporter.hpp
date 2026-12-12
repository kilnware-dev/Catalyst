#pragma once

#include "compiler/compiler.hpp"
#include "core/diagnostic.hpp"

#include <ostream>

namespace driver {
    struct TimingPolicy {
        bool enabled = true;
    };

    enum class DiagnosticColorMode { automatic, always, never };
    enum class DiagnosticHyperlinkMode { automatic, always, never };

    struct DiagnosticPreferences {
        core::DiagnosticFormat format = core::DiagnosticFormat::rich;
        DiagnosticColorMode color = DiagnosticColorMode::automatic;
        DiagnosticHyperlinkMode hyperlinks = DiagnosticHyperlinkMode::automatic;
        bool ascii = false;
        usize terminal_width = 0;
    };

    class CompilationReporter {
      public:
        CompilationReporter(DiagnosticPreferences preferences, TimingPolicy timing, std::ostream& out,
                            std::ostream& err);

        int report_input_open_failure(const std::filesystem::path& input_path) const;
        int report(const compiler::CompilationResult& result) const;

      private:
        core::DiagnosticOptions options_;
        TimingPolicy timing_;
        std::ostream& out_;
        std::ostream& err_;
    };
} // namespace driver
