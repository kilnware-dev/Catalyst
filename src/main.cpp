
#include "core/types.hpp"
#include "server/interface.hpp"
#include "compiler/project.hpp"

#include <CLI/CLI.hpp>

#include <iostream>
#include <string_view> 
#include <vector>
#include <print>
#include <string>
#include <thread>
#include <atomic>

i32 main(i32 argc, char* argv[]) {
	CLI::App app{ "Official cinnabar compiler.", "Catalyst" };
	std::string config_path = "cinnabar.yaml";
	app.add_option("config", config_path, "Path to cinnabar.yaml")
		->check(CLI::ExistingFile);

	auto target = std::string();
	auto* run = app.add_subcommand("run", "Print a target's lexed entry file");
	run->add_option("target", target, "Target name")->required();

	CLI11_PARSE(app, argc, argv);

	try {
		auto config = load_config(config_path);

		if (*run) { project::run_target(config, target); }
		else { project::run_until_exit(config); }
	
	} catch (const std::exception& exc) {
		std::println("Catalyst failed: {}", exc.what());
		return 1;
	}

	return 0;
}
