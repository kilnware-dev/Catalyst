#pragma once

#include "core/diagnostic.hpp"
#include "core/types.hpp"
#include "discovery.hpp"

#include <yaml-cpp/yaml.h>

#include <expected>
#include <filesystem>
#include <future>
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
	std::string project_directory;
	std::filesystem::path build_directory = ".build";
	std::map<std::string, BuildConfiguration> configurations;
	std::vector<Target> targets;
};

std::expected<Config, diagnostic::error> load_config(std::string_view config_path);



struct ProjectManager {
	explicit ProjectManager(const Config& config);


	void run_until_exit();
	void run_target(std::string_view target);
	std::shared_future<LexedSources> start_discovery() const;
	void print_target(std::string_view target, const LexedSources& sources) const;
	bool handle_command(std::string_view command, const std::shared_future<LexedSources>& discovery) const;

	const Config& config;
};
