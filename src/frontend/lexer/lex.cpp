#include "lex.hpp"

#include <cctype>

namespace frontend {
	uchar Lexer::peek(usize amount) const {
		if (amount >= source.size() - position) { return '\0'; }

		return static_cast<uchar>(source[position + amount]);
	}

	uchar Lexer::advance() {
		const auto next = peek();

		if (next == '\n') { result.newlines.push_back(position); }

		if (position < source.size()) { ++position; }

		return next;
	}

	bool Lexer::skip_whitespace() {
		const auto start = position;
		while (position < source.size() && std::isspace(peek())) { advance(); }

		return position != start;
	}

	bool Lexer::can_lex_identifier(uchar next) {
		return std::isalpha(next) || next == '_';
	}

	bool Lexer::can_lex_number(uchar next) {
		return std::isdigit(next);
	}

	bool Lexer::can_lex_operator(uchar next) {
		for (const auto& [spelling, type] : Token::operator_lookup) {
			if (!spelling.empty() && static_cast<uchar>(spelling.front()) == next) { return true; }
		}

		return false;
	}

	Token Lexer::lex_identifier() {
		const auto start = position;
		while (position < source.size() && (std::isalnum(peek()) || peek() == '_')) { advance(); }

		const auto word = source.substr(start, position - start);
		if (const auto found = Token::keyword_lookup.find(word); found != Token::keyword_lookup.end()) {
			return Token::keyword(start, found->second);
		}

		return Token::identifier(start, result.strings.emplace(word));
	}

	Token Lexer::lex_number() {
		const auto start = position;
		while (position < source.size() && (std::isdigit(peek()) || peek() == '.')) { advance(); }

		return Token::number_literal(start, result.strings.emplace(source.substr(start, position - start)));
	}

	Token Lexer::lex_string() {
		const auto start = position;
		advance();
		const auto content = position;

		while (position < source.size() && peek() != '"' && peek() != '\n') { advance(); }

		if (position == source.size() || peek() != '"') {
			return Token::illegal(start, result.strings.emplace(source.substr(start, position - start)));
		}

		const auto symbol = result.strings.emplace(source.substr(content, position - content));
		advance();
		return Token::string_literal(start, symbol);
	}

	Token Lexer::lex_operator() {
		const auto start = position;

		auto longest = std::string_view();
		auto type = Token::Type::none;
		for (const auto& [spelling, candidate] : Token::operator_lookup) {
			if (spelling.size() > longest.size() && source.substr(position).starts_with(spelling)) {
				longest = spelling;
				type = candidate;
			}
		}

		position += longest.size();
		return Token::punctuator(start, type);
	}

	Token Lexer::lex_next() {
		skip_whitespace();

		if (position == source.size()) { return Token::end_of_file(position); }

		const auto next = peek();
		if (next == '"') { return lex_string(); }

		if (can_lex_identifier(next)) { return lex_identifier(); }

		if (can_lex_number(next)) { return lex_number(); }

		if (can_lex_operator(next)) { return lex_operator(); }

		const auto start = position;
		advance();

		const auto symbol = result.strings.emplace(source.substr(start, position - start));
		return Token::illegal(start, symbol);
	}

	void Lexer::lex() {
		while (true) {
			auto token = lex_next();
			const auto type = token.type();

			switch (type) {
			case Token::Type::illegal:
			case Token::Type::punc_hash:
			case Token::Type::punc_lbrace:
			case Token::Type::punc_rbrace:
			case Token::Type::keyw_import:
			case Token::Type::keyw_fn:
			case Token::Type::keyw_var:
			case Token::Type::keyw_let:
			case Token::Type::keyw_class:
			case Token::Type::keyw_union:
			case Token::Type::keyw_enum:
				result.landmarks.push_back(result.tokens.size());
				break;
			default: break;
			}

			result.tokens.push_back(token);

			if (type == Token::Type::eof) { break; }
		}
	}

	TokenBuffer lex(std::string_view source) {
		auto result = TokenBuffer();
		auto lexer = Lexer(source, result);

		lexer.lex();
		return result;
	}
}
