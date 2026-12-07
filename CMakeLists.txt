cmake_minimum_required(VERSION 3.25.0)


set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)

project("Catalyst" VERSION 0.1 LANGUAGES CXX)

find_package(LLVM CONFIG REQUIRED)

add_executable(${PROJECT_NAME}
    "src/main.cpp"
    "backend/llvm_backend.cpp"
    "src/core/arena_allocator.cpp"
    "src/core/string_interner.cpp"
    "src/core/trie.cpp"
    "src/frontend/lexer.cpp"
    "src/intermediate/parser.cpp"
)
target_include_directories(${PROJECT_NAME} PRIVATE "src")
target_include_directories(${PROJECT_NAME} PRIVATE "backend")
target_compile_definitions(${PROJECT_NAME} PRIVATE
    CATALYST_CLANG_EXECUTABLE=L\"${LLVM_TOOLS_BINARY_DIR}/clang.exe\"
)
