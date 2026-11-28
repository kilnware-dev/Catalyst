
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
	std::string config_path;
	app.add_option("config", config_path, "Path to cinnabar.yaml")
		->required()
		->check(CLI::ExistingFile);

	CLI11_PARSE(app, argc, argv);

	try {
		auto manager = CompilationManager(config_path);
		
		std::jthread cli([&] {
				std::string input;
				while (std::getline(std::cin, input)) {
					bool exit = input == "exit";
					// manager.submit(std::move(input));
					if (exit) { return; }
				}
				// manager.submit("exit"); // stop the manager on end-of-input
			});
	
		auto diagnostics = manager.run();
		for (const auto& error : diagnostics.errors) {
			std::println("Error: {}", error.message);
		}
	
	} catch (const std::exception& exc) {
		std::println("Manager failed to start:", exc.what());
		return 1;
	}

	return 0;
}