#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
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
	std::string project_directory;
	std::filesystem::path build_directory = ".build";
	std::map<std::string, BuildConfiguration> configurations;
	std::vector<Target> targets;
};

Config load_config(std::string_view config_path);
