#pragma once

#include "discovery.hpp"

#include <string_view>
#include <vector>

namespace compiler {
	struct ProgramSources {
		std::vector<Source::ID> sources;
	};

	ProgramSources import_sources(const LexedSources& sources, std::string_view project_directory, std::string_view entry);
}
