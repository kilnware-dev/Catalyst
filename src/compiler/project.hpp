#pragma once

#include "config.hpp"
#include "discovery.hpp"

#include <future>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace project {
	struct TargetBuild {
		std::string target;
		std::string configuration;
		std::shared_future<std::filesystem::path> executable;
	};

	void prepare_build_directories(const Config& config);
	std::shared_future<LexedSources> start_discovery(const Config& config);
	std::vector<TargetBuild> start_compilation(const Config& config, const std::shared_future<LexedSources>& discovery);
	bool handle_command(const Config& config, std::string_view command, const std::vector<TargetBuild>& builds, std::vector<std::jthread>& launches);
	void run_until_exit(const Config& config);
}
