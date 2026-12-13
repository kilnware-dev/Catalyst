#pragma once

#include "backend/llvm/backend.hpp"
#include "frontend/source_file.hpp"
#include "intermediate/syntax_plan.hpp"

#include <array>
#include <filesystem>
#include <istream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace compiler {
    struct TimingObservation {
        std::string_view name;
        double milliseconds;
    };

    struct CompilationRequest {
        std::filesystem::path input_path;
        std::filesystem::path output_path;
        std::vector<std::filesystem::path> source_paths;
        backend::ArtifactKind artifact_kind = backend::ArtifactKind::executable;
        std::istream& input;
    };

    enum class CompilationFailureKind { backend, exception };
    enum class PhaseOutcome { complete, failed };

    struct CompilationFailure {
        CompilationFailureKind kind;
        std::string_view phase;
        std::string message;
    };

    struct CompilationStorage {
        StringInterner interner;
        frontend::SourceFileTable source_files;

        CompilationStorage() : source_files(interner) {}
    };

    struct PhaseReport {
        std::string_view name;
        core::Diagnostics diagnostics;
        std::optional<double> elapsed_milliseconds;
        PhaseOutcome outcome = PhaseOutcome::complete;
        backend::CompilationTimings backend_timings;
    };

    struct CompilationReport {
        std::vector<PhaseReport> phases;
        std::array<TimingObservation, 5> timing_observations{};
        usize timing_observation_count = 0;

        void record_timing(TimingObservation observation) noexcept {
            if (timing_observation_count < timing_observations.size()) {
                timing_observations[timing_observation_count++] = observation;
            }
        }
    };

    struct CompilationContext {
        CompilationStorage storage;
        intermediate::SyntaxPlanArena syntax_plans;
        std::filesystem::path input_path;
        std::filesystem::path output_path;
        backend::ArtifactKind artifact_kind = backend::ArtifactKind::executable;
        std::string source_filename;
        CompilationReport report;
    };

    struct ProducedArtifact {
        std::filesystem::path path;
        backend::ArtifactKind kind;
    };

    struct CompilationFailureResult {
        std::shared_ptr<CompilationContext> context;
        std::optional<CompilationFailure> failure;
    };

    struct CompilationSuccess {
        std::shared_ptr<CompilationContext> context;
        ProducedArtifact artifact;
    };

    using CompilationResult = std::variant<CompilationFailureResult, CompilationSuccess>;

    CompilationResult compile(CompilationRequest request);
} // namespace compiler
