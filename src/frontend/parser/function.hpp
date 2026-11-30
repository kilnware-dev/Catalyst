#pragma once

#include "frontend/lexer/token.hpp"
#include "frontend/parser/parse_error.hpp"
#include "frontend/source.hpp"
#include "frontend/types.hpp"

#include <expected>
#include <span>
#include <string>

namespace frontend {
	struct ReturnStatement {
		Source::Position position;
		i32 value;
	};

	struct FunctionDeclaration {
		Source::Position position;
		std::string name;
		Type::ID return_type;
		usize body_begin;
		usize body_end;
	};

	struct FunctionDefinition {
		FunctionDeclaration declaration;
		ReturnStatement body;
	};

	struct Parser {
		Source::ID source;
		std::span<const Token> tokens;
		const StringInterner& strings;
		const Types& types;
		usize token_offset;
		usize cursor = 0;

		std::expected<Token, parse_error> expect(Token::Type type);
		std::expected<FunctionDeclaration, parse_error> parse_function_declaration();
		std::expected<ReturnStatement, parse_error> parse_function_body();
	};
}
