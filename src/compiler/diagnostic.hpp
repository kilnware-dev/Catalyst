#pragma once

#include "frontend/parser/parse_error.hpp"
#include "frontend/lexer/token.hpp"
#include "frontend/source.hpp"

#include <span>
#include <string>
#include <string_view>

namespace diagnostic {
	struct error {
		Source::Position position;
		std::string message;

		error(const frontend::parse_error& detail);
	};

	std::string describe(const error& problem, std::string_view path, std::span<const usize> newlines);
	void report(const error& problem, std::string_view path, std::span<const usize> newlines);
}
