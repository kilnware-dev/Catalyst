#include "function.hpp"

#include <charconv>
#include <format>

namespace frontend {
	std::expected<Token, parse_error> Parser::expect(Token::Type type) {
		const auto token = cursor < tokens.size() ? tokens[cursor] : Token::end_of_file(tokens.empty() ? 0 : tokens.back().position() + 1);

		if (token.type() != type) {
			const auto position = Source::Position(source, static_cast<usize>(token.position()));
			const auto detail = unexpected_token_error(position, type, token);
			return std::unexpected(parse_error(detail, strings));
		}

		++cursor;
		return token;
	}

	std::expected<FunctionDeclaration, parse_error> Parser::parse_function_declaration() {
		using Kind = Token::Type;

		const auto keyword = expect(Kind::keyw_fn);
		if (!keyword) { return std::unexpected(keyword.error()); }

		const auto name = expect(Kind::identifier);
		if (!name) { return std::unexpected(name.error()); }

		const auto open = expect(Kind::punc_lparan);
		if (!open) { return std::unexpected(open.error()); }

		const auto close = expect(Kind::punc_rparan);
		if (!close) { return std::unexpected(close.error()); }

		const auto arrow = expect(Kind::punc_arrow_right);
		if (!arrow) { return std::unexpected(arrow.error()); }

		const auto type = expect(Kind::type_i32);
		if (!type) { return std::unexpected(type.error()); }

		const auto return_type = types.find("i32");
		if (!return_type) { throw std::logic_error("Missing built-in type i32"); }

		const auto body_begin = token_offset + cursor;
		const auto body_start = expect(Kind::punc_lbrace);
		if (!body_start) { return std::unexpected(body_start.error()); }

		const auto position = Source::Position(source, static_cast<usize>(keyword->position()));
		return FunctionDeclaration(position, std::string(strings.lookup(name->symbol())), *return_type, body_begin, token_offset + tokens.size());
	}

	std::expected<ReturnStatement, parse_error> Parser::parse_function_body() {
		using Kind = Token::Type;

		const auto body_start = expect(Kind::punc_lbrace);
		if (!body_start) { return std::unexpected(body_start.error()); }

		const auto keyword_return = expect(Kind::keyw_return);
		if (!keyword_return) { return std::unexpected(keyword_return.error()); }

		const auto number = expect(Kind::literal_number);
		if (!number) { return std::unexpected(number.error()); }

		const auto text = strings.lookup(number->symbol());
		auto value = i32(0);
		const auto conversion = std::from_chars(text.data(), text.data() + text.size(), value);
		if (conversion.ec != std::errc() || conversion.ptr != text.data() + text.size()) {
			return std::unexpected(parse_error(Source::Position(source, static_cast<usize>(number->position())), std::format("Invalid i32 literal '{}'", text)));
		}

		const auto semicolon = expect(Kind::punc_semicolon);
		if (!semicolon) { return std::unexpected(semicolon.error()); }

		const auto body_end = expect(Kind::punc_rbrace);
		if (!body_end) { return std::unexpected(body_end.error()); }

		const auto return_position = Source::Position(source, static_cast<usize>(keyword_return->position()));

		return ReturnStatement(return_position, value);
	}
}
