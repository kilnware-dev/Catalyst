#include "diagnostic.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <print>

namespace diagnostic {
	error::error(const frontend::unexpected_token_error& detail, const frontend::TokenBuffer& tokens)
		: source(detail.source), position(detail.position) {
		const auto type = detail.found.type();

		if (type == frontend::Token::Type::illegal || type == frontend::Token::Type::identifier ||
			type == frontend::Token::Type::literal_number || type == frontend::Token::Type::literal_string) {
			const auto text = tokens.strings.lookup(detail.found.symbol());

			if (type == frontend::Token::Type::illegal && text.size() == 1 && !std::isprint(static_cast<uchar>(text.front()))) {
				message = std::format("Expected {}, found invalid byte 0x{:02X}", detail.expected, static_cast<uchar>(text.front()));
			} else {
				message = std::format("Expected {}, found {} '{}'", detail.expected, type, text);
			}
		} else {
			message = std::format("Expected {}, found {}", detail.expected, type);
		}
	}

	void report(const error& problem, std::string_view path, std::span<const usize> newlines) {
		const auto line_end = std::ranges::lower_bound(newlines, problem.position);
		const auto line = static_cast<usize>(line_end - newlines.begin()) + 1;
		const auto line_start = line_end == newlines.begin() ? 0 : *(line_end - 1) + 1;
		const auto column = problem.position - line_start + 1;

		std::println(stderr, "{}:{}:{}: error: {}", path, line, column, problem.message);
	}
}
