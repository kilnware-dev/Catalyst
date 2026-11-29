#pragma once

#include "config.hpp"
#include "discovery.hpp"

#include <future>
#include <string_view>

namespace project {
	void prepare_build_directories(const Config& config);
	std::shared_future<LexedSources> start_discovery(const Config& config);
	void print_target(const Config& config, std::string_view target, const LexedSources& sources);
	bool handle_command(const Config& config, std::string_view command, const std::shared_future<LexedSources>& discovery);
	void run_until_exit(const Config& config);
	void run_target(const Config& config, std::string_view target);
}
