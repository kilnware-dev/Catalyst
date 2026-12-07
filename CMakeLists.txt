cmake_minimum_required(VERSION 3.25)

project(Catalyst VERSION 0.2 LANGUAGES CXX)

find_package(LLVM CONFIG REQUIRED)
llvm_map_components_to_libnames(CATALYST_LLVM_LIBS core bitwriter support targetparser)

add_executable(Catalyst
    "bootstrap/main.cpp"
    "bootstrap/backend/llvm_backend.cpp"
    "bootstrap/core/arena_allocator.cpp"
    "bootstrap/core/string_interner.cpp"
    "bootstrap/core/trie.cpp"
    "bootstrap/frontend/lexer.cpp"
    "bootstrap/intermediate/parser.cpp"
)
target_compile_features(Catalyst PRIVATE cxx_std_23)
target_include_directories(Catalyst PRIVATE "bootstrap" "bootstrap/backend")
target_include_directories(Catalyst SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFINITION_FLAGS NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_options(Catalyst PRIVATE ${LLVM_DEFINITION_FLAGS})
target_link_libraries(Catalyst PRIVATE ${CATALYST_LLVM_LIBS})
