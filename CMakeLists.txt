cmake_minimum_required(VERSION 3.25)


set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
    CACHE FILEPATH "vcpkg toolchain file")

project(Catalyst VERSION 0.2 LANGUAGES CXX)




find_package(LLVM CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
if(MSVC)
    find_package(LLD CONFIG REQUIRED)
endif()

llvm_map_components_to_libnames(CATALYST_LLVM_LIBS core bitreader bitwriter native support targetparser)

add_executable(bootstrap
    "bootstrap/main.cpp"
    "bootstrap/compiler/compiler.cpp"
    "bootstrap/driver/command_line.cpp"
    "bootstrap/driver/compilation_reporter.cpp"
    "bootstrap/backend/llvm/backend.cpp"
    "bootstrap/backend/llvm/lowering.cpp"
    "bootstrap/backend/llvm/string_literals.cpp"
    "bootstrap/backend/llvm/types.cpp"
    "bootstrap/core/arena_allocator.cpp"
    "bootstrap/core/diagnostic.cpp"
    "bootstrap/core/scoped_timer.cpp"
    "bootstrap/core/terminal.cpp"
    "bootstrap/core/string_interner.cpp"
    "bootstrap/core/trie.cpp"
    "bootstrap/frontend/lexer.cpp"
    "bootstrap/frontend/string_literal.cpp"
    "bootstrap/frontend/syntax_highlighting.cpp"
    "bootstrap/intermediate/semantic.cpp"
    "bootstrap/intermediate/grammar/matcher.cpp"
    "bootstrap/intermediate/grammar/source_directive_plan.cpp"
    "bootstrap/intermediate/grammar/declaration_scaffold.cpp"
    "bootstrap/intermediate/grammar/plan_inspection.cpp"
    "bootstrap/intermediate/constant_expression.cpp"
    "bootstrap/intermediate/ir/program.cpp"
    "bootstrap/intermediate/ir/canonical_type.cpp"
    "bootstrap/intermediate/ir/body_verifier.cpp"
    "bootstrap/intermediate/ir/source_lowering.cpp"
    "bootstrap/intermediate/constraint_logic.cpp"
    "bootstrap/intermediate/declaration_visibility.cpp"
    "bootstrap/intermediate/template_instantiation.cpp"
)

target_compile_features(bootstrap PRIVATE cxx_std_23)
target_include_directories(bootstrap PRIVATE "bootstrap")
target_include_directories(bootstrap SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFINITION_FLAGS NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_options(bootstrap PRIVATE ${LLVM_DEFINITION_FLAGS})

if(MSVC)
    target_compile_options(bootstrap PRIVATE /bigobj)
    target_include_directories(bootstrap SYSTEM PRIVATE ${LLD_INCLUDE_DIRS})
    target_link_libraries(bootstrap PRIVATE CLI11::CLI11 ${CATALYST_LLVM_LIBS} lldCOFF lldCommon)
else()
    # Non-MSVC builds use their configured compiler as the platform linker driver.
    file(TO_CMAKE_PATH "${CMAKE_CXX_COMPILER}" CATALYST_LINKER_DRIVER_PATH)
    target_compile_definitions(bootstrap PRIVATE "CATALYST_LINKER_DRIVER=\"${CATALYST_LINKER_DRIVER_PATH}\"")
    target_link_libraries(bootstrap PRIVATE CLI11::CLI11 ${CATALYST_LLVM_LIBS})
endif()

