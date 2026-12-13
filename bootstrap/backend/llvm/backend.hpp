#pragma once

#include "core/diagnostic.hpp"
#include "frontend/token.hpp"
#include "intermediate/ir/program.hpp"

#include <filesystem>
#include <optional>
#include <string_view>

namespace backend {
    enum class ArtifactKind { executable, bitcode, object, assembly, llvm_ir };

    struct CompilationTimings {
        std::optional<double> llvm_initialization_ms;
        std::optional<double> llvm_ir_generation_ms;
        std::optional<double> llvm_module_verification_ms;
        std::optional<double> llvm_bitcode_round_trip_ms;
        std::optional<double> bitcode_file_emission_ms;
        std::optional<double> llvm_optimization_passes_ms;
        std::optional<double> llvm_codegen_pipeline_setup_ms;
        std::optional<double> llvm_machine_code_generation_ms;
        std::optional<double> native_artifact_emission_ms;
        std::optional<double> linker_process_startup_ms;
        std::optional<double> linking_ms;
        std::size_t llvm_defined_function_count = 0;
        bool linking_requested = false;
        bool linker_runs_in_process = false;
    };

    template <typename AST>
    core::Result<void> compile(const AST& ast, const intermediate::ir::Program& program, const frontend::TokenBuffer& tokens,
                               const std::filesystem::path& output, ArtifactKind artifact_kind, CompilationTimings& timings);

} // namespace backend
