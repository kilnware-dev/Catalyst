#include "parse_error.hpp"

#include <cctype>
#include <format>
#include <utility>

namespace frontend {
	unexpected_token_error::unexpected_token_error(Source::Position position, Token::Type expected, Token found)
		: position(position), expected(expected), found(found) {}

	parse_error::parse_error(Source::Position position, std::string message)
		: source_error(position, std::move(message)) {}

	parse_error::parse_error(const unexpected_token_error& detail, const StringInterner& strings)
		: source_error(detail.position, "") {
		const auto type = detail.found.type();

		if (type == Token::Type::illegal || type == Token::Type::identifier || type == Token::Type::literal_number || type == Token::Type::literal_string) {
			const auto text = strings.lookup(detail.found.symbol());

			if (type == Token::Type::illegal && text.size() == 1 && !std::isprint(static_cast<uchar>(text.front()))) {
				message = std::format("Expected {}, found invalid byte 0x{:02X}", detail.expected, static_cast<uchar>(text.front()));
			} else {
				message = std::format("Expected {}, found {} '{}'", detail.expected, type, text);
			}
		} else {
			message = std::format("Expected {}, found {}", detail.expected, type);
		}
	}
}
