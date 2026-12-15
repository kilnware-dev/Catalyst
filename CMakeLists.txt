cmake_minimum_required(VERSION 3.25)

project(Catalyst VERSION 0.2 LANGUAGES CXX)

option(CATALYST_ENABLE_ASAN "Build Catalyst with AddressSanitizer" OFF)

find_package(CLI11 CONFIG REQUIRED)
find_package(magic_enum CONFIG REQUIRED)
find_package(Catch2 CONFIG REQUIRED)
find_package(LLVM CONFIG REQUIRED)

llvm_map_components_to_libnames(CATALYST_LLVM_LIBRARIES
    Analysis
    AsmParser
    BitReader
    BitWriter
    CodeGen
    Core
    MC
    native
    nativecodegen
    Support
    Target
)

add_library(catalyst OBJECT
    src/driver/command_line.cpp
    src/core/arena_allocator.cpp
    src/core/diagnostic.cpp
    src/core/identifier_table.cpp
    src/frontend/source.cpp
    src/frontend/source_registration.cpp
    src/frontend/lexer/lexer.cpp
    src/frontend/grammar/production.cpp
    src/frontend/grammar/trie.cpp
    src/frontend/parser/parser.cpp
    src/frontend/parser/engine.cpp
    src/frontend/parser/selection.cpp
    src/frontend/ast/builder.cpp
    src/frontend/ast/build.cpp
    src/frontend/ast/grammar.cpp
    src/frontend/ast/decl/function.cpp
    src/frontend/ast/decl/class.cpp
    src/frontend/ast/decl/variable.cpp
    src/frontend/ast/expr/call.cpp
    src/frontend/ast/expr/boolean.cpp
    src/frontend/ast/expr/binary.cpp
    src/frontend/ast/expr/nullptr.cpp
    src/frontend/ast/expr/integer.cpp
    src/frontend/ast/expr/reference.cpp
    src/frontend/ast/expr/string.cpp
    src/frontend/ast/expr/size.cpp
    src/frontend/ast/expr/new.cpp
    src/frontend/ast/expr/unary.cpp
    src/frontend/ast/stmt/block.cpp
    src/frontend/ast/stmt/return.cpp
    src/frontend/ast/stmt/conditional.cpp
    src/frontend/ast/stmt/for.cpp
    src/frontend/ast/stmt/discard.cpp
    src/frontend/ast/stmt/loop_control.cpp
    src/frontend/ast/storage.cpp
    src/frontend/ast/type/type.cpp
    src/intermediate/instantiation/instantiator.cpp
    src/intermediate/program.cpp
    src/intermediate/type_resolution.cpp
    src/intermediate/function_instance.cpp
    src/intermediate/class_instance.cpp
    src/intermediate/construction_lowering.cpp
    src/intermediate/lvalue_lowering.cpp
    src/intermediate/statement_lowering.cpp
    src/intermediate/loop_lowering.cpp
    src/intermediate/expression_lowering.cpp
    src/intermediate/result_dispatch_lowering.cpp
    src/intermediate/lifetime_lowering.cpp
    src/backend/llvm/backend.cpp
    src/backend/llvm/lowering.cpp
)

target_compile_features(catalyst PUBLIC cxx_std_23)
target_include_directories(catalyst PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(catalyst SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
if(MSVC)
    find_package(LLD CONFIG REQUIRED)
    string(REPLACE "\\" "/" CATALYST_MSVC_LIBRARY_PATHS "$ENV{LIB}")
    string(REPLACE ";" "|" CATALYST_MSVC_LIBRARY_PATHS "${CATALYST_MSVC_LIBRARY_PATHS}")
    target_compile_definitions(catalyst PRIVATE CATALYST_MSVC_LIBRARY_PATHS="${CATALYST_MSVC_LIBRARY_PATHS}")
    target_link_libraries(catalyst PRIVATE lldCOFF lldCommon)
else()
    target_compile_definitions(catalyst PRIVATE CATALYST_LINKER_DRIVER="${CMAKE_CXX_COMPILER}")
endif()
target_link_libraries(catalyst PRIVATE CLI11::CLI11 magic_enum::magic_enum ${CATALYST_LLVM_LIBRARIES})

add_executable(Catalyst src/main.cpp)
target_link_libraries(Catalyst PRIVATE catalyst CLI11::CLI11 magic_enum::magic_enum ${CATALYST_LLVM_LIBRARIES})

if(CATALYST_ENABLE_ASAN)
    target_compile_definitions(catalyst PUBLIC
        _DISABLE_STRING_ANNOTATION
        _DISABLE_VECTOR_ANNOTATION
    )
    target_compile_options(catalyst PUBLIC /fsanitize=address)
    target_compile_definitions(Catalyst PRIVATE
        _DISABLE_STRING_ANNOTATION
        _DISABLE_VECTOR_ANNOTATION
    )
    target_compile_options(Catalyst PRIVATE /fsanitize=address)
    target_link_options(Catalyst PRIVATE /INCREMENTAL:NO)
    set_target_properties(catalyst PROPERTIES COMPILE_PDB_NAME catalyst_asan)
    set_target_properties(Catalyst PROPERTIES
        COMPILE_PDB_NAME Catalyst_asan
        PDB_NAME Catalyst_asan
        OUTPUT_NAME Catalyst_asan
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(catalyst_tests
        src/tests/gll/test.cpp
        src/tests/gll/headers.cpp
        src/tests/cinnabar/grammar.cpp
        src/tests/cinnabar/ast.cpp
        src/tests/cinnabar/diagnostics.cpp
    )
    target_link_libraries(catalyst_tests PRIVATE catalyst Catch2::Catch2WithMain ${CATALYST_LLVM_LIBRARIES})
    if(CATALYST_ENABLE_ASAN)
        target_compile_definitions(catalyst_tests PRIVATE
            _DISABLE_STRING_ANNOTATION
            _DISABLE_VECTOR_ANNOTATION
        )
        target_compile_options(catalyst_tests PRIVATE /fsanitize=address)
        target_link_options(catalyst_tests PRIVATE /INCREMENTAL:NO)
    endif()
    add_test(NAME catalyst_tests COMMAND catalyst_tests)
endif()
