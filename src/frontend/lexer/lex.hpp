#pragma once

#include "token.hpp"

#include <string_view>

namespace frontend {
	struct Lexer {
		std::string_view source;
		TokenBuffer& result;
		usize position = 0;

		uchar peek(usize amount = 0) const;
		uchar advance();
		bool skip_whitespace();
		static bool can_lex_identifier(uchar next);
		static bool can_lex_number(uchar next);
		static bool can_lex_operator(uchar next);
		Token lex_identifier();
		Token lex_number();
		Token lex_string();
		Token lex_operator();
		Token lex_next();
		void lex();
	};

	TokenBuffer lex(std::string_view source);
}
