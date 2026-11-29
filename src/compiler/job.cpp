#include "job.hpp"

#include "frontend/lexer.hpp"

#include <print>

CompilationJob::CompilationJob(const Config::Target& target) : target(target) {
	thread = std::jthread([this](std::stop_token stop) { compile(stop); });
}

void CompilationJob::compile(std::stop_token) {
	std::println("Compilation of '{}' is not implemented", target.name);
}
