#pragma once

#include "core/diagnostic.hpp"
#include "core/types.hpp"

#include <yaml-cpp/yaml.h>

#include <expected>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

struct Config {
	struct BuildConfiguration {
		enum class Optimization {
			O1,
			O2,
			O3,
		};
		std::vector<std::string> defines;
		Optimization optimization;
		bool debug_info;
	};

	struct Target {
		enum class Kind {
			executable,
			static_library,
			dynamic_library
		};
		std::string name;
		std::string entry;
		std::vector<std::string> dirs;
		Kind kind;
	};
	
	std::string cinnabar;
	std::string edition;
	std::filesystem::path build_directory = ".build";
	std::map<std::string, BuildConfiguration> configurations;
	std::vector<Target> targets;
};

std::expected<Config, diagnostic::error> load_config(std::string_view config_path);



struct CompilationManager {
	CompilationManager(std::string_view config_path);


	diagnostic run();

	Config config;
};
