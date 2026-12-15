cmake_minimum_required(VERSION 3.25)

project(Crucible VERSION 0.2 LANGUAGES CXX)

option(CRUCIBLE_ENABLE_ASAN "Build Crucible with AddressSanitizer" OFF)

find_package(CLI11 CONFIG REQUIRED)
find_package(magic_enum CONFIG REQUIRED)
find_package(Catch2 CONFIG REQUIRED)
find_package(LLVM CONFIG REQUIRED)
find_package(Threads REQUIRED)
if(WIN32)
    find_program(CRUCIBLE_ARCHIVE_TOOL NAMES llvm-lib HINTS "${LLVM_TOOLS_BINARY_DIR}")
else()
    find_program(CRUCIBLE_ARCHIVE_TOOL NAMES llvm-ar HINTS "${LLVM_TOOLS_BINARY_DIR}")
endif()

llvm_map_components_to_libnames(LLVM_COMPONENT_LIBRARIES
    Analysis
    AsmParser
    BitReader
    BitWriter
    CodeGen
    Core
    MC
    Passes
    native
    nativecodegen
    Support
    Target
)

set(COMPILER_SOURCES
    src/core/arena_allocator.cpp
    src/core/diagnostic.cpp
    src/core/identifier_table.cpp
    src/driver/command_line.cpp
    src/driver/compilation_session.cpp
    src/driver/daemon/daemon.cpp
    src/driver/daemon/local_transport.cpp
    src/driver/daemon/manifest.cpp
    src/frontend/ast/build.cpp
    src/frontend/ast/builder.cpp
    src/frontend/ast/decl/class.cpp
    src/frontend/ast/decl/function.cpp
    src/frontend/ast/decl/variable.cpp
    src/frontend/ast/expr/binary.cpp
    src/frontend/ast/expr/boolean.cpp
    src/frontend/ast/expr/call.cpp
    src/frontend/ast/expr/integer.cpp
    src/frontend/ast/expr/new.cpp
    src/frontend/ast/expr/nullptr.cpp
    src/frontend/ast/expr/reference.cpp
    src/frontend/ast/expr/size.cpp
    src/frontend/ast/expr/string.cpp
    src/frontend/ast/expr/unary.cpp
    src/frontend/ast/grammar.cpp
    src/frontend/ast/stmt/block.cpp
    src/frontend/ast/stmt/conditional.cpp
    src/frontend/ast/stmt/discard.cpp
    src/frontend/ast/stmt/for.cpp
    src/frontend/ast/stmt/loop_control.cpp
    src/frontend/ast/stmt/return.cpp
    src/frontend/ast/storage.cpp
    src/frontend/ast/type/type.cpp
    src/frontend/grammar/production.cpp
    src/frontend/grammar/trie.cpp
    src/frontend/lexer/lexer.cpp
    src/frontend/parser/engine.cpp
    src/frontend/parser/parser.cpp
    src/frontend/parser/selection.cpp
    src/frontend/source.cpp
    src/frontend/source_registration.cpp
    src/intermediate/class_instance.cpp
    src/intermediate/construction_lowering.cpp
    src/intermediate/expression_lowering.cpp
    src/intermediate/function_instance.cpp
    src/intermediate/instantiation/instantiator.cpp
    src/intermediate/lifetime_lowering.cpp
    src/intermediate/loop_lowering.cpp
    src/intermediate/lvalue_lowering.cpp
    src/intermediate/program.cpp
    src/intermediate/result_dispatch_lowering.cpp
    src/intermediate/statement_lowering.cpp
    src/intermediate/type_resolution.cpp
    src/backend/llvm/backend.cpp
    src/backend/llvm/lowering.cpp
    src/frontend/library/interface.cpp
    src/frontend/library/native.cpp
)

function(configure_compiler_target target)
    target_compile_features(${target} PRIVATE cxx_std_23)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_include_directories(${target} SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
    target_link_libraries(${target} PRIVATE
        CLI11::CLI11
        magic_enum::magic_enum
        ${LLVM_COMPONENT_LIBRARIES}
        Threads::Threads
    )

    if(CRUCIBLE_ARCHIVE_TOOL)
        file(TO_CMAKE_PATH "${CRUCIBLE_ARCHIVE_TOOL}" CRUCIBLE_ARCHIVE_PATH)
        target_compile_definitions(${target} PRIVATE CRUCIBLE_ARCHIVER="${CRUCIBLE_ARCHIVE_PATH}")
    endif()

    if(WIN32)
        target_link_libraries(${target} PRIVATE Advapi32 Shell32)
    endif()

    if(MSVC)
        string(REPLACE "\\" "/" MSVC_LIBRARY_PATHS "$ENV{LIB}")
        string(REPLACE ";" "|" MSVC_LIBRARY_PATHS "${MSVC_LIBRARY_PATHS}")
        target_compile_definitions(${target} PRIVATE CRUCIBLE_MSVC_LIBRARY_PATHS="${MSVC_LIBRARY_PATHS}")
    else()
        target_compile_definitions(${target} PRIVATE CRUCIBLE_LINKER_DRIVER="${CMAKE_CXX_COMPILER}")
    endif()

    if(CRUCIBLE_ENABLE_ASAN)
        target_compile_definitions(${target} PRIVATE
            _DISABLE_STRING_ANNOTATION
            _DISABLE_VECTOR_ANNOTATION
        )
        target_compile_options(${target} PRIVATE /fsanitize=address)
    endif()
endfunction()

if(MSVC)
    find_package(LLD CONFIG REQUIRED)
endif()

add_executable(Crucible
    src/main.cpp
    ${COMPILER_SOURCES}
)
configure_compiler_target(Crucible)
set_target_properties(Crucible PROPERTIES OUTPUT_NAME crucible)
if(MSVC)
    target_link_libraries(Crucible PRIVATE lldCOFF lldCommon)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(CrucibleTests
        ${COMPILER_SOURCES}
        src/tests/gll/headers.cpp
        src/tests/gll/test.cpp
        src/tests/cinnabar/ast.cpp
        src/tests/cinnabar/diagnostics.cpp
        src/tests/cinnabar/grammar.cpp
        src/tests/cinnabar/session.cpp
        src/tests/cinnabar/libraries.cpp
        src/tests/daemon/coordinator.cpp
    )
    configure_compiler_target(CrucibleTests)
    target_link_libraries(CrucibleTests PRIVATE Catch2::Catch2WithMain)
    if(MSVC)
        target_link_libraries(CrucibleTests PRIVATE lldCOFF lldCommon)
    endif()
    add_test(NAME CrucibleTests COMMAND CrucibleTests)
endif()

if(CRUCIBLE_ENABLE_ASAN)
    if(TARGET Crucible)
        target_link_options(Crucible PRIVATE /INCREMENTAL:NO)
        set_target_properties(Crucible PROPERTIES
            COMPILE_PDB_NAME Crucible_asan
            PDB_NAME Crucible_asan
            OUTPUT_NAME crucible_asan
        )
    endif()
    if(TARGET CrucibleTests)
        target_link_options(CrucibleTests PRIVATE /INCREMENTAL:NO)
    endif()
endif()
