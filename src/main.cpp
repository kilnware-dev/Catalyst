
#include "core/types.hpp"
#include "compiler/project.hpp"

#include <print>

i32 main(i32 argc, char*[]) {
	if (argc != 1) {
		std::println(stderr, "Catalyst does not accept command-line arguments. Start Catalyst and enter commands in its console.");
		return 1;
	}

	try {
		auto config = load_config("cinnabar.yaml");
		project::run_until_exit(config);
	
	} catch (const std::exception& exc) {
		std::println("Catalyst failed: {}", exc.what());
		return 1;
	}

	return 0;
}
