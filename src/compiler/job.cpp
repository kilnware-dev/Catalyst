#include "job.hpp"

#include "frontend/lexer.hpp"

#include <print>

CompilationJob::CompilationJob(const Config::Target& target) : target(target) {
	thread = std::jthread([this](std::stop_token stop) { compile(stop); });
}	ompiling {}", this->target.name);
	std::println("{} ready!", this->target.name);
}
