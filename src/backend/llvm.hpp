#pragma once

#include "compiler/config.hpp"
#include "compiler/discovery.hpp"
#include "frontend/parser/function.hpp"
#include "frontend/types.hpp"

#include <filesystem>
#include <span>

namespace backend {
	void emit_ir(const std::filesystem::path& path, std::span<const frontend::FunctionDefinition> functions, const frontend::Types& types, const LexedSources& sources, const Config::BuildConfiguration& configuration);
	void link_executable(const std::filesystem::path& ir, const std::filesystem::path& executable, const Config::BuildConfiguration& configuration);
}
