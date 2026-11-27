
#include "types.hpp"
#include "core/error.hpp"
#include "daemon/daemon.hpp"

#include <CLI\CLI.hpp>

#include <iostream>
#include <string_view> 
#include <vector>
#include <print>

const char* code = R"(
var Foo : i32 = 50.3; void
0i32 return something;

)";



int main(int argc, char* argv[]) {
	CLI::App app{ "Burner compiler daemon" };



	return 0;
}