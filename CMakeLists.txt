cmake_minimum_required(VERSION 3.25)

project(Catalyst VERSION 0.2 LANGUAGES CXX)

add_library(catalyst OBJECT
    src/compiler.cpp
    src/driver/command_line.cpp
    src/core/arena_allocator.cpp
    src/core/diagnostic.cpp
    src/core/identifier_table.cpp
    src/frontend/source.cpp
    src/frontend/lexer/lexer.cpp
    src/frontend/grammar/production.cpp
    src/frontend/grammar/trie.cpp
    src/frontend/parser/parser.cpp
    src/frontend/parser/engine.cpp
    src/frontend/ast/builder.cpp
    src/frontend/ast/storage.cpp
    src/frontend/ast/type/type.cpp
)

add_library(catalyst_entry OBJECT src/main.cpp)
foreach(target catalyst catalyst_entry)
    target_compile_features(${target} PUBLIC cxx_std_23)
    target_include_directories(${target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
endforeach()

include(CTest)
if(BUILD_TESTING)
    add_executable(gll_tests tests/gll/test.cpp tests/gll/headers.cpp)
    target_link_libraries(gll_tests PRIVATE catalyst)
    add_test(NAME gll COMMAND gll_tests)
endif()
