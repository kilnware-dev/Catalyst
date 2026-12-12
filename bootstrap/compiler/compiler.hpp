#pragma once

#include "backend/llvm/backend.hpp"
#include "frontend/source_file.hpp"

#include <filesystem>
#include <functional>
#include <istream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace compiler {
    enum class TimedStage { source_loading, lexing, source_registration_and_parsing, semantic_analysis, backend_total };

    struct TimingEvent {
        TimedStage stage;
        double milliseconds;
    };

    using TimingSink = std::function<void(TimingEvent)>;

    struct CompilationRequest {
        std::filesystem::path input_path;
        std::filesystem::path output_path;
        std::vector<std::filesystem::path> source_paths;
        std::istream& input; // Borrowed for the synchronous compile call and never retained in the result.
        TimingSink timing_sink; // Optional, invoked synchronously; reporting failures do not affect compilation.
    };

    enum class CompilationStage { source_loading, lexing, parsing, semantic_analysis, code_generation };

    enum class CompilationFailureKind { backend, exception };

    struct CompilationFailure {
        CompilationFailureKind kind;
        CompilationStage stage;
        std::string message;
    };

    enum class CompilationResultState { before_source_diagnostics, source_diagnostics, semantic_diagnostics, backend };

    enum class ArtifactKind { executable, bitcode };

    struct CompilationStorage {
        StringInterner interner;
        frontend::SourceFileTable source_files;

        CompilationStorage() : source_files(interner) {}
    };

    struct CompilationResult {
        CompilationResult() : storage(std::make_unique<CompilationStorage>()) {}
        CompilationResult(const CompilationResult&) = delete;
        CompilationResult& operator=(const CompilationResult&) = delete;
        CompilationResult(CompilationResult&&) = default;
        CompilationResult& operator=(CompilationResult&&) = default;

        std::unique_ptr<CompilationStorage> storage;
        std::filesystem::path input_path;
        std::filesystem::path output_path;
        ArtifactKind artifact_kind = ArtifactKind::executable;
        core::SourceFileId entry_source;
        std::string source_filename;
        core::Diagnostics source_diagnostics;
        core::Diagnostics semantic_diagnostics;
        CompilationResultState state = CompilationResultState::before_source_diagnostics;
        std::optional<CompilationFailure> failure;
        backend::CompilationTimings backend_timings;

        bool source_diagnostics_ready() const noexcept {
            return state != CompilationResultState::before_source_diagnostics;
        }
        bool semantic_diagnostics_ready() const noexcept {
            return state == CompilationResultState::semantic_diagnostics || state == CompilationResultState::backend;
        }
        bool backend_was_attempted() const noexcept { return state == CompilationResultState::backend; }
        bool succeeded() const noexcept { return backend_was_attempted() && !failure; }
    };

    CompilationResult compile(CompilationRequest request);
} // namespace compiler
