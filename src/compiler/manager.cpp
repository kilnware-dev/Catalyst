#include "manager.hpp"

#include "job.hpp"

#include <print>
#include <string>
#include <iostream>
#include <string>

std::expected<Config, diagnostic::error> load_config(std::string_view config_path) {
	auto fail = [&](std::string_view reason) {
		return std::unexpected(diagnostic::error("Couldn't load config '{}': {}", config_path, reason));
	};

	try {
		const YAML::Node root = YAML::LoadFile(std::string(config_path));
		if (!root.IsMap()) { return fail("Root must be a map"); }

		Config config;
		config.cinnabar = root["cinnabar"].as<std::string>();
		config.edition = root["edition"].as<std::string>();
		{
			const YAML::Node build = root["build"];
			if (!build.IsMap()) { return fail("'build' must be a map"); }
			if (build["directory"]) { config.build_directory = build["directory"].as<std::string>(); }
			{
				const YAML::Node configurations = build["configurations"];
				if (!configurations.IsMap() || configurations.size() == 0) { return fail("'build.configurations' must be a non-empty map"); }
				for (const auto& item : configurations) {
					const auto name = item.first.as<std::string>();
					const YAML::Node settings = item.second;
					if (!settings.IsMap()) { return fail("Each build configuration must be a map"); }
					const auto optimization = settings["optimization"].as<std::string>();
					Config::BuildConfiguration::Optimization level;
					if (optimization == "O1") { level = Config::BuildConfiguration::Optimization::O1; }
					else if (optimization == "O2") { level = Config::BuildConfiguration::Optimization::O2; }
					else if (optimization == "O3") { level = Config::BuildConfiguration::Optimization::O3; }
					else { return fail("Optimization must be 'O1', 'O2', or 'O3'"); }
					config.configurations.insert_or_assign(name, Config::BuildConfiguration{
						.defines = settings["defines"] ? settings["defines"].as<std::vector<std::string>>() : std::vector<std::string>{},
						.optimization = level,
						.debug_info = settings["debug-info"].as<bool>()
					});
				}
			}
		}
		if (config.build_directory.empty()) { config.build_directory = ".build"; }
		for (const auto& [configuration, settings] : config.configurations) {
			const std::filesystem::path name(configuration);
			if (configuration.empty() || name == "." || name == ".." || name != name.filename()) {
				return fail("Configuration names must be single directory names");
			}
		}

		const YAML::Node targets = root["targets"];
		if (!targets || !targets.IsSequence()) { return fail("'targets' must be a sequence"); }
		for (const YAML::Node target_node : targets) {
			if (!target_node.IsMap()) { return fail("Each target must be a map"); }

			Config::Target target;
			target.name = target_node["name"].as<std::string>();
			target.entry = target_node["entry"].as<std::string>();

			YAML::Node dirs = target_node["dir"];
			if (!dirs) { dirs = target_node["dirs"]; }
			if (!dirs || !dirs.IsSequence()) { return fail("Target 'dir' must be a sequence"); }
			target.dirs = dirs.as<std::vector<std::string>>();
			config.targets.emplace_back(std::move(target));

			const YAML::Node kind_node = target_node["kind"];
			if (!kind_node) { return fail("Target requires field 'kind'"); }

			const std::string kind = kind_node.as<std::string>();
			if (kind == "executable") { target.kind = Config::Target::Kind::executable; }
			else if (kind == "static") { target.kind = Config::Target::Kind::static_library; }
			else if (kind == "dynamic") { target.kind = Config::Target::Kind::dynamic_library; }
			else { return fail(std::format("Unknown target type '{}'; expected executable, static, or dynamic", kind)); }
		}

		// const YAML::Node providers = root["providers"];
		// if (providers) {
		// 	if (!providers.IsSequence()) { return fail("'providers' must be a sequence"); }
		// 	for (const YAML::Node provider_node : providers) {
		// 		if (!provider_node.IsMap()) { return fail("Each provider must be a map"); }
		//
		// 		Config::Provider provider;
		// 		provider.name = provider_node["name"].as<std::string>();
		// 		provider.executable = provider_node["executable"].as<std::string>();
		//
		// 		const YAML::Node search_paths = provider_node["search-paths"];
		// 		if (search_paths) {
		// 			if (!search_paths.IsSequence()) { return fail("Provider 'search-paths' must be a sequence"); }
		// 			provider.search_paths = search_paths.as<std::vector<std::string>>();
		// 		}
		// 		config.providers.push_back(std::move(provider));
		// 	}
		// }

		// const YAML::Node compilers = root["compilers"];
		// if (compilers) {
		// 	if (!compilers.IsSequence()) { return fail("'compilers' must be a sequence"); }
		// 	for (const YAML::Node compiler_node : compilers) {
		// 		if (!compiler_node.IsMap()) { return fail("Each compiler must be a map"); }
		//
		// 		Config::Compiler compiler;
		// 		compiler.name = compiler_node["name"].as<std::string>();
		// 		compiler.files = compiler_node["files"].as<std::vector<std::string>>();
		// 		compiler.command = compiler_node["command"].as<std::string>();
		// 		compiler.arguments = compiler_node["arguments"].as<std::vector<std::string>>();
		// 		config.compilers.push_back(std::move(compiler));
		// 	}
		// }

		return config;
	} catch (const YAML::Exception& exception) {
		return fail(exception.what());
	}
}
CompilationManager::CompilationManager(std::string_view config_path) {
	{
		auto config_result = load_config(config_path);
		if (!config_result) { throw std::runtime_error(config_result.error().message); }
		config = std::move(config_result.value());
	}

	const auto project_directory = std::filesystem::absolute(std::filesystem::path(config_path)).parent_path();

	for (const auto& [configuration, settings] : config.configurations) {
		const auto configuration_directory = project_directory / config.build_directory / configuration;
		
		for (const auto* directory : { "bin", "obj", "lib", "dep" }) {
			std::filesystem::create_directories(configuration_directory / directory);
		}
	}
}

diagnostic CompilationManager::run() {
	std::vector<CompilationJob> jobs;
	jobs.reserve(config.targets.size());

	for (const auto& target : config.targets) {
		jobs.emplace_back(target);
	}

	std::jthread cli([&](std::stop_token stop) {
		std::string input;
		while (std::getline(std::cin, input)) {
			auto line = std::istringstream(input);
			std::string first;

			if (input == "exit" || stop.stop_requested()) { break; }
			if (input == "run") {

			}
		}
	});

	cli.join();

	for (auto& job : jobs) {
		job.cancel();
		job.wait();
	}

	return diagnostic();
}
