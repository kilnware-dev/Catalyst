#pragma once

#include "frontend/parser/parse_error.hpp"
#include "frontend/lexer/token.hpp"
#include "frontend/source.hpp"

#include <span>
#include <string>
#include <string_view>

namespace diagnostic {
	struct error {
		Source::ID source;
		usize position;
		std::string message;

		error(const frontend::unexpected_token_error& detail, const frontend::TokenBuffer& tokens);
	};

	void report(const error& problem, std::string_view path, std::span<const usize> newlines);
}
