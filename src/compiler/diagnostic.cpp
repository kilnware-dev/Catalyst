#include "diagnostic.hpp"

#include <algorithm>
#include <format>
#include <print>

namespace diagnostic {
	error::error(const frontend::parse_error& detail)
		: position(detail.position), message(std::format("Parse error: {}", detail.message)) {}

	std::string describe(const error& problem, std::string_view path, std::span<const usize> newlines) {
		const auto line_end = std::ranges::lower_bound(newlines, problem.position.offset);
		const auto line = static_cast<usize>(line_end - newlines.begin()) + 1;
		const auto line_start = line_end == newlines.begin() ? 0 : *(line_end - 1) + 1;
		const auto column = problem.position.offset - line_start + 1;

		return std::format("{}:{}:{}: error: {}", path, line, column, problem.message);
	}

	void report(const error& problem, std::string_view path, std::span<const usize> newlines) {
		std::println(stderr, "{}", describe(problem, path, newlines));
	}
}
