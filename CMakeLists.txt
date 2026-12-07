cmake_minimum_required(VERSION 3.25)

project(Catalyst VERSION 0.2 LANGUAGES CXX)

find_package(LLVM CONFIG REQUIRED)
llvm_map_components_to_libnames(CATALYST_LLVM_LIBS core bitreader bitwriter native support targetparser)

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
target_include_directories(Catalyst PRIVATE "bootstrap")
target_include_directories(Catalyst SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFINITION_FLAGS NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_options(Catalyst PRIVATE ${LLVM_DEFINITION_FLAGS})
file(TO_CMAKE_PATH "${CMAKE_CXX_COMPILER}" CATALYST_LINKER_DRIVER_PATH)
target_compile_definitions(Catalyst PRIVATE "CATALYST_LINKER_DRIVER=\"${CATALYST_LINKER_DRIVER_PATH}\"")
target_link_libraries(Catalyst PRIVATE ${CATALYST_LLVM_LIBS})
