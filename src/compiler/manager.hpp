#pragma once

#include "core/diagnostic.hpp"
#include "core/types.hpp"

#include <yaml-cpp/yaml.h>

#include <expected>
#include <thread>
#include <string_view>
#include <system_error>
#include <vector>

struct Config {
	
	std::string cinnabar;
	std::string edition;
	struct Target {
		enum class Kind {
			executable,
			static_library,
			dynamic_library
		};
		std::string name;
		// entry is resolved from the location of cinnabar.yaml, which is project root
		std::string entry;
		std::vector<std::string> dirs;
		Kind kind;
	};
	std::vector<Target> targets;
};

std::expected<Config, diagnostic::error> load_config(std::string_view config_path);



struct CompilationManager {
	CompilationManager(std::string_view config_path);


	diagnostic run();

	Config config;
};
