#include "functions.hpp"
#include "diagnostic.hpp"

#include <algorithm>
#include <filesystem>
#include <format>
#include <future>
#include <set>
#include <stdexcept>
#include <thread>

namespace compiler {
	std::vector<frontend::FunctionDeclaration> declare_functions(const ProgramSources& program, const LexedSources& sources, const frontend::Types& types) {
		using Kind = frontend::Token::Type;

		struct Task {
			const LexedSource* source;
			usize start;
			usize end;
		};

		auto tasks = std::vector<Task>();

		for (const auto id : program.sources) {
			const auto file = std::ranges::find_if(sources.sources, [&](const LexedSource& source) { return source.id.value() == id.value(); });
			if (file == sources.sources.end()) { throw std::logic_error("Program source was not lexed"); }

			const auto& tokens = file->tokens.tokens;
			auto cursor = usize(0);

			while (tokens.at(cursor).type() != Kind::eof) {
				if (tokens.at(cursor).type() == Kind::punc_hash && tokens.at(cursor + 1).type() == Kind::keyw_import) {
					if (tokens.at(cursor + 2).type() != Kind::literal_string) { throw std::runtime_error("Only quoted source imports are supported"); }

					const auto name = file->tokens.strings.lookup(tokens.at(cursor + 2).symbol());
					if (std::filesystem::path(name).extension() != ".cb") { throw std::runtime_error(std::format("Unsupported import '{}'", name)); }

					cursor += 3;
					continue;
				}

				if (tokens.at(cursor).type() != Kind::keyw_fn) {
					throw std::runtime_error(std::format("Unsupported top-level token {} at byte {} in '{}'", tokens.at(cursor).type(), tokens.at(cursor).position(), sources.paths[id.value()]));
				}

				const auto start = cursor;
				auto depth = usize(0);
				auto opened = false;
				auto landmark = std::ranges::lower_bound(file->tokens.landmarks, start);

				for (; landmark != file->tokens.landmarks.end(); ++landmark) {
					const auto kind = tokens.at(*landmark).type();

					if (kind == Kind::punc_lbrace) { opened = true; ++depth; }
					if (kind == Kind::punc_rbrace && opened && --depth == 0) { break; }
				}

				if (landmark == file->tokens.landmarks.end()) { throw std::runtime_error(std::format("Unclosed function body in '{}'", sources.paths[id.value()])); }

				cursor = *landmark + 1;
				const auto* input = &*file;

				tasks.push_back(Task(input, start, cursor));
			}
		}

		auto functions = std::vector<frontend::FunctionDeclaration>();
		auto names = std::set<std::string>();

		const auto workers = std::max(1u, std::thread::hardware_concurrency());

		for (usize first = 0; first < tasks.size(); first += workers) {
			auto pending = std::vector<std::future<std::expected<frontend::FunctionDeclaration, frontend::parse_error>>>();
			const auto end = std::min(tasks.size(), first + workers);

			for (usize index = first; index < end; ++index) {
				const auto task = tasks[index];
				pending.push_back(std::async(std::launch::async, [task, &types] {
					const auto tokens = std::span<const frontend::Token>(task.source->tokens.tokens).subspan(task.start, task.end - task.start);
					auto parser = frontend::Parser(task.source->id, tokens, task.source->tokens.strings, types, task.start);
					return parser.parse_function_declaration();
				}));
			}

			for (usize index = first; index < end; ++index) {
				auto declaration = pending[index - first].get();

				if (!declaration) {
					const auto* source = tasks[index].source;
					const auto problem = diagnostic::error(declaration.error());
					throw std::runtime_error(diagnostic::describe(problem, sources.paths[source->id.value()], source->tokens.newlines));
				}

				if (!names.insert(declaration->name).second) { throw std::runtime_error(std::format("Duplicate function '{}'", declaration->name)); }

				functions.push_back(std::move(*declaration));
			}
		}

		return functions;
	}

	std::vector<frontend::FunctionDefinition> parse_function_bodies(const std::vector<frontend::FunctionDeclaration>& functions, const LexedSources& sources, const frontend::Types& types) {
		struct Task {
			const LexedSource* source;
			usize start;
			usize end;
		};

		auto tasks = std::vector<Task>();

		for (const auto& function : functions) {
			const auto id = function.position.source;
			const auto file = std::ranges::find_if(sources.sources, [&](const LexedSource& source) { return source.id.value() == id.value(); });
			if (file == sources.sources.end()) { throw std::logic_error("Function source was not lexed"); }

			const auto* input = &*file;
			const auto start = function.body_begin;

			tasks.push_back(Task(input, start, function.body_end));
		}

		auto definitions = std::vector<frontend::FunctionDefinition>();

		const auto workers = std::max(1u, std::thread::hardware_concurrency());

		for (usize first = 0; first < tasks.size(); first += workers) {
			auto pending = std::vector<std::future<std::expected<frontend::ReturnStatement, frontend::parse_error>>>();
			const auto end = std::min(tasks.size(), first + workers);

			for (usize index = first; index < end; ++index) {
				const auto task = tasks[index];
				pending.push_back(std::async(std::launch::async, [task, &types] {
					const auto tokens = std::span<const frontend::Token>(task.source->tokens.tokens).subspan(task.start, task.end - task.start);
					auto parser = frontend::Parser(task.source->id, tokens, task.source->tokens.strings, types, task.start);
					return parser.parse_function_body();
				}));
			}

			for (usize index = first; index < end; ++index) {
				auto body = pending[index - first].get();

				if (!body) {
					const auto* source = tasks[index].source;
					const auto problem = diagnostic::error(body.error());
					throw std::runtime_error(diagnostic::describe(problem, sources.paths[source->id.value()], source->tokens.newlines));
				}

				definitions.push_back(frontend::FunctionDefinition(functions[index], *body));
			}
		}

		return definitions;
	}
}
