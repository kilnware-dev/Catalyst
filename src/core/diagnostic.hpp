#pragma once

#include <string>
#include <system_error>
#include <format>
#include <vector>

struct diagnostic {
	struct error {
		std::string message;

		template<typename...Args>
		error(std::format_string<Args...> fmt, Args&&... args)
			: message(std::format(fmt, std::forward<Args>(args)...)) {}

	};
	std::vector<error> errors;

};
