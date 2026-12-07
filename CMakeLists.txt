cmake_minimum_required(VERSION 3.25.0)


set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)

project("Catalyst" VERSION 0.1 LANGUAGES CXX)

add_executable(${PROJECT_NAME}
    "src/main.cpp"
    "src/core/arena_allocator.cpp"
    "src/core/string_interner.cpp"
    "src/core/trie.cpp"
    "src/frontend/lexer.cpp"
    "src/intermediate/parser.cpp"
)
target_include_directories(${PROJECT_NAME} PRIVATE "src")
