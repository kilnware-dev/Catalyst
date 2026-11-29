#include "interface.hpp"


#include <iostream>
#include <print>
#include <string>

void run_console(std::istream& input, const std::function<bool(std::string_view)>& handle_command) {
	auto command = std::string();

	while (std::getline(input, command)) {
		if (!handle_command(command)) { break; }
	}
}

