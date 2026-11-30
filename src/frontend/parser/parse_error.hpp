#pragma once

#include "frontend/source.hpp"
#include "frontend/lexer/token.hpp"

#include <string>

namespace frontend {
	struct source_error {
		Source::Position position;
		std::string message;
	};

	struct unexpected_token_error {
		Source::Position position;
		Token::Type expected;
		Token found;

		unexpected_token_error(Source::Position position, Token::Type expected, Token found);
	};

	struct parse_error : source_error {
		parse_error(Source::Position position, std::string message);
		parse_error(const unexpected_token_error& detail, const StringInterner& strings);
	};
}
