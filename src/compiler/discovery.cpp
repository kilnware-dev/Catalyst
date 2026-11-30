#include "discovery.hpp"
#include "frontend/lexer/lex.hpp"

#include <condition_variable>
#include <cctype>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <print>
#include <queue>
#include <stdexcept>
#include <thread>

struct LexedFile {
	Source::ID source;
	frontend::TokenBuffer tokens;
};

struct DiscoveryTasks {
	std::mutex mutex;
	std::condition_variable completed;
	std::queue<LexedFile> results;
	std::exception_ptr failure;
	usize pending = 0;
	std::vector<std::jthread> workers;
};

void register_source(LexedSources& sources, std::string_view path) {
	const auto resolved = std::filesystem::weakly_canonical(std::filesystem::path(path)).string();
	if (sources.source_ids.contains(resolved)) { return; }

	const auto id = Source::ID(sources.paths.size());
	sources.source_ids.emplace(resolved, id);
	sources.paths.push_back(resolved);
}

void start_lexing(DiscoveryTasks& tasks, LexedSources& sources, Source::ID source) {
	const auto path = sources.paths[source.value()];
	auto input = std::ifstream(path, std::ios::binary);

	if (!input) { throw std::runtime_error(std::format("Could not open source file '{}'", path)); }

	auto text = std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
	if (input.bad()) { throw std::runtime_error(std::format("Could not read source file '{}'", path)); }

	tasks.workers.emplace_back([&tasks, source, text = std::move(text)] {
		try {
			auto tokens = frontend::lex(text);
			{
				auto lock = std::lock_guard(tasks.mutex);
				tasks.results.push(LexedFile(source, std::move(tokens)));
			}
		} catch (...) {
			auto lock = std::lock_guard(tasks.mutex);
			tasks.failure = std::current_exception();
		}

		tasks.completed.notify_one();
	});

	++tasks.pending;
}

LexedFile wait_for_lexing(DiscoveryTasks& tasks) {
	auto lock = std::unique_lock(tasks.mutex);

	tasks.completed.wait(lock, [&] { return tasks.failure || !tasks.results.empty(); });

	if (tasks.failure) { std::rethrow_exception(tasks.failure); }

	auto result = std::move(tasks.results.front());
	tasks.results.pop();
	--tasks.pending;

	return result;
}

std::vector<std::string> find_imports(const LexedSources& sources, Source::ID source, const frontend::TokenBuffer& lexed) {
	auto imports = std::vector<std::string>();
	using Type = frontend::Token::Type;

	for (const auto index : lexed.landmarks) {
		if (lexed.tokens[index].type() != Type::keyw_import) { continue; }

		if (index + 1 >= lexed.tokens.size() || lexed.tokens[index + 1].type() != Type::literal_string) {
			continue;
		}

		const auto name = lexed.strings.lookup(lexed.tokens[index + 1].symbol());
		const auto parent = std::filesystem::path(sources.paths[source.value()]).parent_path();
		imports.push_back((parent / std::filesystem::path(name)).string());
	}

	return imports;
}

void print_tokens(std::string_view path, const frontend::TokenBuffer& tokens) {
	std::println("Lexed {}:", path);

	for (const auto& token : tokens.tokens) {
		const auto type = token.type();
		if (type == frontend::Token::Type::illegal) {
			const auto text = tokens.strings.lookup(token.symbol());

			if (text.size() == 1 && !std::isprint(static_cast<uchar>(text.front()))) {
				std::println("  {} at {}: 0x{:02X}", type, token.position(), static_cast<uchar>(text.front()));
			} else {
				std::println("  {} at {}: {}", type, token.position(), text);
			}
		} else if (type == frontend::Token::Type::identifier || type == frontend::Token::Type::literal_number || type == frontend::Token::Type::literal_string) {
			std::println("  {} at {}: {}", type, token.position(), tokens.strings.lookup(token.symbol()));
		} else {
			std::println("  {} at {}", type, token.position());
		}
	}
}

LexedSources discover_sources(std::string_view project_directory, std::span<const std::string_view> entries) {
	auto sources = LexedSources();
	auto tasks = DiscoveryTasks();
	const auto directory = std::filesystem::path(project_directory);

	for (const auto& entry : entries) {
		const auto path = directory / std::filesystem::path(entry);
		if (std::filesystem::exists(path)) { register_source(sources, path.string()); }
	}

	auto next_source = usize(0);
	while (true) {
		while (next_source < sources.paths.size()) {
			const auto source = Source::ID(next_source++);
			if (std::filesystem::path(sources.paths[source.value()]).extension() == ".cb") {
				start_lexing(tasks, sources, source);
			}
		}

		if (tasks.pending == 0) { break; }

		auto file = wait_for_lexing(tasks);

		for (const auto& path : find_imports(sources, file.source, file.tokens)) {
			if (std::filesystem::path(path).extension() != ".cb") { continue; }
			if (!std::filesystem::exists(path)) { continue; }
			register_source(sources, path);
		}

		sources.sources.push_back(LexedSource(file.source, std::move(file.tokens)));
	}

	return sources;
}
