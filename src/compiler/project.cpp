#include "project.hpp"
#include "backend/llvm.hpp"
#include "functions.hpp"
#include "program.hpp"
#include "server/interface.hpp"
#include "server/process.hpp"

#include <algorithm>
#include <format>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <print>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

void project::prepare_build_directories(const Config& config) {
	for (const auto& [configuration, settings] : config.configurations) {
		const auto configuration_directory = std::filesystem::path(config.project_directory) / config.build_directory / configuration;
		
		for (const auto* directory : { "bin", "obj", "lib", "dep" }) {
			std::filesystem::create_directories(configuration_directory / directory);
		}
	}
}

std::shared_future<LexedSources> project::start_discovery(const Config& config) {
	auto target_entries = std::vector<std::string>();
	target_entries.reserve(config.targets.size());
	std::ranges::transform(config.targets, std::back_inserter(target_entries), &Config::Target::entry);

	auto roots = std::vector<std::string>();
	for (const auto& target : config.targets) {
		for (const auto& root : target.dirs) { roots.push_back(root); }
	}

	return std::async(std::launch::async, [directory = config.project_directory, build_directory = config.build_directory, target_entries = std::move(target_entries), roots = std::move(roots)]() mutable {
		const auto project_directory = std::filesystem::path(directory);
		const auto build_root = std::filesystem::weakly_canonical(project_directory / build_directory);
		auto visited = std::unordered_set<std::string>();

		for (const auto& root : roots) {
			const auto resolved = std::filesystem::weakly_canonical(project_directory / root);
			if (!visited.insert(resolved.string()).second) { continue; }

			for (auto it = std::filesystem::recursive_directory_iterator(resolved); it != std::filesystem::recursive_directory_iterator(); ++it) {
				if (it->is_directory() && std::filesystem::weakly_canonical(it->path()) == build_root) {
					it.disable_recursion_pending();
					continue;
				}

				if (it->is_regular_file() && it->path().extension() == ".cb") { target_entries.push_back(it->path().string()); }
			}
		}

		auto entries = std::vector<std::string_view>();
		entries.reserve(target_entries.size());
		std::ranges::transform(target_entries, std::back_inserter(entries), [](std::string_view entry) { return entry; });

		return discover_sources(directory, entries);
	}).share();
}

std::vector<project::TargetBuild> project::start_compilation(const Config& config, const std::shared_future<LexedSources>& discovery) {
	auto builds = std::vector<TargetBuild>();
	auto names = std::unordered_set<std::string>();

	for (const auto& target : config.targets) {
		const auto name = std::filesystem::path(target.name);
		if (target.name.empty() || name == "." || name == ".." || name != name.filename()) { throw std::runtime_error("Target names must be single file names"); }
		if (!names.insert(target.name).second) { throw std::runtime_error(std::format("Duplicate target '{}'", target.name)); }
	}

	for (const auto& target : config.targets) {
		for (const auto& [configuration, settings] : config.configurations) {
			const auto* selected_target = &target;
			const auto* selected_configuration = &settings;
			const auto directory = std::filesystem::path(config.project_directory) / config.build_directory / configuration;

			auto executable = std::async(std::launch::async, [&config, discovery, selected_target, selected_configuration, directory] {
				if (selected_target->kind != Config::Target::Kind::executable) { throw std::runtime_error("Only executable targets are supported"); }

				const auto& sources = discovery.get();
				const auto program = compiler::import_sources(sources, config.project_directory, selected_target->entry);
				const auto types = frontend::Types();
				const auto functions = compiler::declare_functions(program, sources, types);
				const auto definitions = compiler::parse_function_bodies(functions, sources, types);

				const auto ir = directory / "obj" / (selected_target->name + ".ll");
#ifdef _WIN32
				const auto binary = directory / "bin" / (selected_target->name + ".exe");
#else
				const auto binary = directory / "bin" / selected_target->name;
#endif
				backend::emit_ir(ir, definitions, types, sources, *selected_configuration);
				backend::link_executable(ir, binary, *selected_configuration);

				return binary;
			}).share();

			builds.push_back(TargetBuild(target.name, configuration, std::move(executable)));
		}
	}

	return builds;
}

void project::run_until_exit(const Config& config) {
	prepare_build_directories(config);

	const auto discovery = start_discovery(config);
	const auto builds = start_compilation(config, discovery);
	auto launches = std::vector<std::jthread>();

	run_console(std::cin, [&](std::string_view command) { return handle_command(config, command, builds, launches); });

	discovery.get();
}

bool project::handle_command(const Config& config, std::string_view command, const std::vector<TargetBuild>& builds, std::vector<std::jthread>& launches) {
	auto input = std::istringstream(std::string(command));
	auto name = std::string();
	if (!(input >> name)) { return true; }

	auto commands = std::unordered_map<std::string_view, std::function<bool()>>();
	commands.emplace("exit", [] { return false; });

	commands.emplace("run", [&] {
		auto target = std::string();
		auto option = std::string();
		auto configuration = std::string();

		if (!(input >> target >> option >> configuration) || option != "--config") {
			std::println("Usage: run <target> --config <configuration>");
			return true;
		}

		const auto found = std::ranges::find_if(builds, [&](const TargetBuild& build) { return build.target == target && build.configuration == configuration; });
		if (found == builds.end()) {
			std::println("Unknown target '{}' or configuration '{}'", target, configuration);
			return true;
		}

		std::println("Starting '{}' in a new terminal when compilation is ready.", target);

		launches.emplace_back([executable = found->executable, target] {
			try {
				launch_in_terminal(executable.get());
				std::println("Started '{}' in a new terminal.", target);
			} catch (const std::exception& error) {
				std::println(stderr, "Could not run '{}': {}", target, error.what());
			}
		});

		return true;
	});

	commands.emplace("list", [&] {
		usize i = 0;
		for (const auto& target : config.targets) {
			std::println("{}: {}", i++, target.name);
		}

		return true;
	});

	const auto found = commands.find(name);
	if (found == commands.end()) {
		std::println("Invalid command: '{}'", name);
		return true;
	}

	return found->second();
}
