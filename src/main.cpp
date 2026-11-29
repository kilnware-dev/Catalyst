
#include "core/types.hpp"
#include "server/interface.hpp"
#include "core/diagnostic.hpp"
#include "compiler/manager.hpp"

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

	auto config = load_config(config_path);
	if (!config) {
		std::println("Error: {}", config.error().message);
		return 1;
	}

	try {
		auto manager = ProjectManager(*config);
		if (*run) { manager.run_target(target); }
		else { manager.run_until_exit(); }
	
	} catch (const std::exception& exc) {
		std::println("Manager failed: {}", exc.what());
		return 1;
	}

	return 0;
}
