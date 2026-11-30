#pragma once 

#include "core/types.hpp"

#include <yaml-cpp/yaml.h>

#include <expected>
#include <functional>
#include <iosfwd>
#include <string_view>
#include <vector>
#include <system_error>

void run_console(std::istream& input, const std::function<bool(std::string_view)>& handle_command);
