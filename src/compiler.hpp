#pragma once

#include "core/diagnostic.hpp"
#include "frontend/source.hpp"

#include <optional>
#include <string>
#include <vector>


struct CompilationOptions {
    bool emit_ir = false;
};

enum class CompilationStage { None, Lexing, Parsing, Analysis, Lowering, Verification, CodeGeneration };

struct CompilationResult {
    CompilationStage completed_stage = CompilationStage::None;
    std::optional<std::string> output_path;
    core::Diagnostics diagnostics;
};

CompilationResult compile(frontend::SourceFileTable& sources, const CompilationOptions& options);

