#include "project.hpp"
#include "server/interface.hpp"

#include <algorithm>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <print>
#include <sstream>
#include <string>
#include <unordered_map>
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

	return std::async(std::launch::async, [directory = config.project_directory, target_entries = std::move(target_entries)] {
		auto entries = std::vector<std::string_view>();
		entries.reserve(target_entries.size());
		std::ranges::transform(target_entries, std::back_inserter(entries), [](std::string_view entry) { return entry; });

		return discover_sources(directory, entries);
	}).share();
}

void project::print_target(const Config& config, std::string_view name, const LexedSources& sources) {
	const auto target = std::ranges::find(config.targets, name, &Config::Target::name);
	if (target == config.targets.end()) {
		std::println("Unknown target: {}", name);
		return;
	}

	const auto path = std::filesystem::weakly_canonical(std::filesystem::path(config.project_directory) / target->entry).string();
	const auto source = sources.source_ids.find(path);
	if (source == sources.source_ids.end()) {
		std::println("No source registered for target '{}'", name);
		return;
	}

	const auto file = std::ranges::find_if(sources.sources, [&](const LexedSource& lexed) {
		return lexed.id.value() == source->second.value();
	});
	if (file != sources.sources.end()) {
		print_tokens(path, file->tokens);
	}
}

void project::run_target(const Config& config, std::string_view target) {
	prepare_build_directories(config);

	const auto discovery = start_discovery(config);
	print_target(config, target, discovery.get());
}

void project::run_until_exit(const Config& config) {
	prepare_build_directories(config);

	const auto discovery = start_discovery(config);

	run_console(std::cin, [&](std::string_view command) { return handle_command(config, command, discovery); });

	discovery.get();
}

bool project::handle_command(const Config& config, std::string_view command, const std::shared_future<LexedSources>& discovery) {
	auto input = std::istringstream(std::string(command));
	auto name = std::string();
	input >> name;

	auto commands = std::unordered_map<std::string_view, std::function<bool()>>();
	commands.emplace("exit", [] { return false; });

	commands.emplace("run", [&] {
		auto target = std::string();
		if (input >> target) { print_target(config, target, discovery.get()); }
		else { std::println("Usage: run <target>"); }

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
