#pragma once

#include "frontend/lexer.hpp"

#include <span>
#include <string>
#include <unordered_map>
#include <vector>

struct Source {
	using ID = frontend::identifier<Source, usize>;
};

struct LexedSource {
	Source::ID id;
	frontend::TokenBuffer tokens;
};

struct LexedSources {
	std::unordered_map<std::string, Source::ID> source_ids;
	std::vector<std::string> paths;
	std::vector<LexedSource> sources;
};

void register_source(LexedSources& sources, std::string_view path);
std::vector<std::string> find_imports(const LexedSources& sources, Source::ID source, const frontend::TokenBuffer& tokens);
void print_tokens(std::string_view path, const frontend::TokenBuffer& tokens);
LexedSources discover_sources(std::string_view project_directory, std::span<const std::string_view> entries);
