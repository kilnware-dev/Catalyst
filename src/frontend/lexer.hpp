#pragma once

#include "string_interner.hpp"
#include "token.hpp"
#include "core/types.hpp"

#include <string_view>
#include <vector>

namespace frontend {
	struct TokenBuffer {
		std::vector<Token> tokens;
		StringInterner strings;
		std::vector<usize> landmarks;
	};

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
		Token lex_operator();
		Token lex_next();
		void lex();
	};

	TokenBuffer lex(std::string_view source);
}
