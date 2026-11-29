#pragma once

#include "frontend/source.hpp"
#include "frontend/lexer/token.hpp"

namespace frontend {
	struct parse_error {
		Source::ID source;
		usize position;
	};

	struct unexpected_token_error : parse_error {
		Token::Type expected;
		Token found;

		unexpected_token_error(Source::ID source, Token::Type expected, Token found);
	};
}
