#pragma once

#include "discovery.hpp"
#include "program.hpp"
#include "frontend/parser/function.hpp"
#include "frontend/types.hpp"

#include <vector>

namespace compiler {
	std::vector<frontend::FunctionDeclaration> declare_functions(const ProgramSources& program, const LexedSources& sources, const frontend::Types& types);
	std::vector<frontend::FunctionDefinition> parse_function_bodies(const std::vector<frontend::FunctionDeclaration>& functions, const LexedSources& sources, const frontend::Types& types);
}
