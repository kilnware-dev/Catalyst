#pragma once 

#include "core/types.hpp"
#include "core/diagnostic.hpp"

#include <yaml-cpp/yaml.h>

#include <expected>
#include <functional>
#include <iosfwd>
#include <string_view>
#include <vector>
#include <system_error>

std::expected<void, diagnostic::error> init_server(std::string_view config_path);
void run_server();

void run_console(std::istream& input, const std::function<bool(std::string_view)>& handle_command);
