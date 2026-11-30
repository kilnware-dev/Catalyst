#include "program.hpp"

#include <filesystem>
#include <format>
#include <stdexcept>

namespace compiler {
	ProgramSources import_sources(const LexedSources& sources, std::string_view project_directory, std::string_view entry) {
		const auto path = std::filesystem::weakly_canonical(std::filesystem::path(project_directory) / entry).string();
		const auto first = sources.source_ids.find(path);
		if (first == sources.source_ids.end()) { throw std::runtime_error(std::format("Entry source '{}' was not discovered", path)); }

		auto lexed = std::vector<const LexedSource*>(sources.paths.size(), nullptr);
		for (const auto& source : sources.sources) { lexed.at(source.id.value()) = &source; }

		auto program = ProgramSources();
		auto pending = std::vector<Source::ID>(1, first->second);
		auto included = std::vector<bool>(lexed.size(), false);

		while (!pending.empty()) {
			const auto id = pending.back();
			pending.pop_back();

			if (included.at(id.value())) { continue; }
			included[id.value()] = true;

			const auto* file = lexed.at(id.value());
			if (!file) { throw std::runtime_error(std::format("Source '{}' was not lexed", sources.paths[id.value()])); }

			program.sources.push_back(id);

			for (const auto& imported_path : find_imports(sources, id, file->tokens)) {
				if (std::filesystem::path(imported_path).extension() != ".cb") { continue; }
				if (!std::filesystem::exists(imported_path)) { throw std::runtime_error(std::format("Imported source '{}' was not found", imported_path)); }

				const auto resolved = std::filesystem::weakly_canonical(imported_path).string();
				const auto imported = sources.source_ids.find(resolved);
				if (imported == sources.source_ids.end()) { throw std::runtime_error(std::format("Imported source '{}' was not discovered", resolved)); }

				pending.push_back(imported->second);
			}
		}

		return program;
	}
}
