#pragma once

#include "backend/llvm/backend.hpp"
#include "frontend/parser/parser.hpp"

#include <chrono>
#include <map>
#include <ostream>
#include <string>

enum class terminal_preference {
    automatic,
    always,
    never
};

int run_command_line(int argc, char* argv[]);

struct CompilationPhaseTimings {
    std::chrono::nanoseconds input_read{};
    std::chrono::nanoseconds builtin_registration{};
    std::chrono::nanoseconds lexing{};
    std::chrono::nanoseconds source_registration{};
    std::chrono::nanoseconds grammar_setup{};
    std::chrono::nanoseconds parsing{};
    frontend::ParserStatistics parser_statistics{};
    std::chrono::nanoseconds ast_construction{};
    std::chrono::nanoseconds intermediate_lowering{};
    backend::CompilationTimings backend;
    std::chrono::nanoseconds total{};

    void print_phase(std::ostream& output, const char* name, std::chrono::nanoseconds duration) const;
    void print(std::ostream& output) const;
};

template <typename Enum>
std::map<std::string, Enum> enum_choices();

