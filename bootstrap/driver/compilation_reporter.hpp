#pragma once

#include "backend/llvm/backend.hpp"
#include "core/diagnostic.hpp"
#include "frontend/source_file.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <ostream>
#include <string>

namespace driver {
    struct TimingPolicy {
        bool enabled = true;
    };

    enum class CompilationStage { source_loading, lexing, parsing, semantic_analysis, code_generation };

    enum class CompilationFailureKind { backend, exception };

    struct CompilationFailure {
        CompilationFailureKind kind;
        CompilationStage stage;
        std::string message;
    };

    enum class CompilationOutcomeState { before_source_diagnostics, source_diagnostics, semantic_diagnostics, backend };

    enum class ArtifactKind { executable, bitcode };

    struct CompilationStorage {
        StringInterner interner;
        frontend::SourceFileTable source_files;

        CompilationStorage() : source_files(interner) {}
    };

    struct CompilationOutcome {
        CompilationOutcome() : storage(std::make_unique<CompilationStorage>()) {}
        CompilationOutcome(const CompilationOutcome&) = delete;
        CompilationOutcome& operator=(const CompilationOutcome&) = delete;
        CompilationOutcome(CompilationOutcome&&) = default;
        CompilationOutcome& operator=(CompilationOutcome&&) = default;

        std::unique_ptr<CompilationStorage> storage;
        std::filesystem::path output_path;
        ArtifactKind artifact_kind = ArtifactKind::executable;
        core::SourceFileId entry_source;
        std::string source_filename;
        core::Diagnostics source_diagnostics;
        core::Diagnostics semantic_diagnostics;
        CompilationOutcomeState state = CompilationOutcomeState::before_source_diagnostics;
        std::optional<CompilationFailure> failure;
        backend::CompilationTimings backend_timings;

        bool source_diagnostics_ready() const noexcept {
            return state != CompilationOutcomeState::before_source_diagnostics;
        }
        bool semantic_diagnostics_ready() const noexcept {
            return state == CompilationOutcomeState::semantic_diagnostics || state == CompilationOutcomeState::backend;
        }
        bool backend_was_attempted() const noexcept { return state == CompilationOutcomeState::backend; }
        bool succeeded() const noexcept { return backend_was_attempted() && !failure; }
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
        int report(const CompilationOutcome& outcome, const std::filesystem::path& requested_source) const;

      private:
        core::DiagnosticOptions options_;
        TimingPolicy timing_;
        std::ostream& out_;
        std::ostream& err_;
    };
} // namespace driver
