#include "config.hpp"

#include <yaml-cpp/yaml.h>

#include <format>
#include <stdexcept>
#include <utility>

Config load_config(std::string_view config_path) {
	auto fail = [&](std::string_view reason) {
		return std::runtime_error(std::format("Couldn't load config '{}': {}", config_path, reason));
	};

	try {
		const YAML::Node root = YAML::LoadFile(std::string(config_path));
		if (!root.IsMap()) { throw fail("Root must be a map"); }

		Config config;
		config.project_directory = std::filesystem::absolute(std::filesystem::path(config_path)).parent_path().string();
		config.cinnabar = root["cinnabar"].as<std::string>();
		config.edition = root["edition"].as<std::string>();
		{
			const YAML::Node build = root["build"];
			if (!build.IsMap()) { throw fail("'build' must be a map"); }

			if (build["directory"]) { config.build_directory = build["directory"].as<std::string>(); }

			{
				const YAML::Node configurations = build["configurations"];
				if (!configurations.IsMap() || configurations.size() == 0) { throw fail("'build.configurations' must be a non-empty map"); }

				for (const auto& item : configurations) {
					const auto name = item.first.as<std::string>();
					const YAML::Node settings = item.second;
					if (!settings.IsMap()) { throw fail("Each build configuration must be a map"); }

					const auto optimization = settings["optimization"].as<std::string>();
					Config::BuildConfiguration::Optimization level;
					if (optimization == "O1") { level = Config::BuildConfiguration::Optimization::O1; }
					else if (optimization == "O2") { level = Config::BuildConfiguration::Optimization::O2; }
					else if (optimization == "O3") { level = Config::BuildConfiguration::Optimization::O3; }
					else { throw fail("Optimization must be 'O1', 'O2', or 'O3'"); }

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
				throw fail("Configuration names must be single directory names");
			}
		}

		const YAML::Node targets = root["targets"];
		if (!targets || !targets.IsSequence()) { throw fail("'targets' must be a sequence"); }

		for (const YAML::Node target_node : targets) {
			if (!target_node.IsMap()) { throw fail("Each target must be a map"); }

			Config::Target target;
			target.name = target_node["name"].as<std::string>();
			target.entry = target_node["entry"].as<std::string>();

			YAML::Node dirs = target_node["dir"];
			if (!dirs) { dirs = target_node["dirs"]; }
			if (!dirs || !dirs.IsSequence()) { throw fail("Target 'dir' must be a sequence"); }
			target.dirs = dirs.as<std::vector<std::string>>();

			const YAML::Node kind_node = target_node["kind"];
			if (!kind_node) { throw fail("Target requires field 'kind'"); }

			const std::string kind = kind_node.as<std::string>();
			if (kind == "executable") { target.kind = Config::Target::Kind::executable; }
			else if (kind == "static") { target.kind = Config::Target::Kind::static_library; }
			else if (kind == "dynamic") { target.kind = Config::Target::Kind::dynamic_library; }
			else { throw fail(std::format("Unknown target type '{}'; expected executable, static, or dynamic", kind)); }

			config.targets.emplace_back(std::move(target));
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
		throw fail(exception.what());
	}
}
