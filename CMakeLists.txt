cmake_minimum_required(VERSION 3.25)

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
    "bootstrap/intermediate/constraint_logic.cpp"
    "bootstrap/intermediate/declaration_visibility.cpp"
    "bootstrap/intermediate/template_instantiation.cpp"
)

add_executable(canonical_type_identity_check EXCLUDE_FROM_ALL
    "tests/canonical_type_identity.cpp"
    "bootstrap/intermediate/ir/program.cpp"
    "bootstrap/intermediate/ir/canonical_type.cpp"
)
target_compile_features(canonical_type_identity_check PRIVATE cxx_std_23)
target_include_directories(canonical_type_identity_check PRIVATE "bootstrap")

add_executable(semantic_fact_context_check EXCLUDE_FROM_ALL
    "tests/semantic_fact_context.cpp"
    "bootstrap/core/arena_allocator.cpp"
    "bootstrap/core/string_interner.cpp"
    "bootstrap/intermediate/constant_expression.cpp"
    "bootstrap/intermediate/ir/body_verifier.cpp"
    "bootstrap/intermediate/ir/program.cpp"
    "bootstrap/frontend/lexer.cpp"
)
target_compile_features(semantic_fact_context_check PRIVATE cxx_std_23)
target_include_directories(semantic_fact_context_check PRIVATE "bootstrap")

add_executable(external_type_identity_check EXCLUDE_FROM_ALL
    "tests/external_type_identity.cpp"
    "bootstrap/intermediate/ir/external_type_identity.cpp"
)
target_compile_features(external_type_identity_check PRIVATE cxx_std_23)
target_include_directories(external_type_identity_check PRIVATE "bootstrap")

add_executable(syntax_graph_inspection_check EXCLUDE_FROM_ALL
    "tests/syntax_graph_inspection.cpp"
    "bootstrap/core/arena_allocator.cpp"
    "bootstrap/core/string_interner.cpp"
    "bootstrap/frontend/lexer.cpp"
    "bootstrap/intermediate/constant_expression.cpp"
    "bootstrap/intermediate/grammar/matcher.cpp"
    "bootstrap/intermediate/grammar/source_directive_plan.cpp"
    "bootstrap/intermediate/grammar/declaration_scaffold.cpp"
    "bootstrap/intermediate/template_instantiation.cpp"
    "bootstrap/intermediate/ir/program.cpp"
    "bootstrap/intermediate/ir/external_type_identity.cpp"
)
target_compile_features(syntax_graph_inspection_check PRIVATE cxx_std_23)
target_include_directories(syntax_graph_inspection_check PRIVATE "bootstrap")

add_executable(plan_inspection_check EXCLUDE_FROM_ALL
    "tests/plan_inspection.cpp"
    "bootstrap/core/arena_allocator.cpp"
    "bootstrap/core/string_interner.cpp"
    "bootstrap/frontend/lexer.cpp"
    "bootstrap/intermediate/grammar/plan_inspection.cpp"
)
target_compile_features(plan_inspection_check PRIVATE cxx_std_23)
target_include_directories(plan_inspection_check PRIVATE "bootstrap")
set_target_properties(plan_inspection_check PROPERTIES OUTPUT_NAME "plan_inspection_check_debug")

add_executable(parser_coverage_audit_check EXCLUDE_FROM_ALL
    "tests/parser_coverage_audit.cpp"
    "bootstrap/intermediate/grammar/coverage_audit.cpp"
    "bootstrap/intermediate/grammar/plan_inspection.cpp"
)
target_compile_features(parser_coverage_audit_check PRIVATE cxx_std_23)
target_include_directories(parser_coverage_audit_check PRIVATE "bootstrap")
set_target_properties(parser_coverage_audit_check PROPERTIES OUTPUT_NAME "parser_coverage_audit_check_debug")

file(GLOB_RECURSE CINNABAR_COMPILER_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cb")
set(CATALYST_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Catalyst${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(
    OUTPUT "${CATALYST_OUTPUT}"
    COMMAND "$<TARGET_FILE:bootstrap>" "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cb" -o "${CATALYST_OUTPUT}"
    DEPENDS bootstrap ${CINNABAR_COMPILER_SOURCES}
    VERBATIM
    COMMENT "Building Catalyst from Cinnabar sources"
)
add_custom_target(Catalyst
    COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_BINARY_DIR}" --component Catalyst
    DEPENDS "${CATALYST_OUTPUT}"
    USES_TERMINAL
    VERBATIM
    COMMENT "Installing Catalyst to KILNWARE_ROOT/bin")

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

if(NOT DEFINED ENV{KILNWARE_ROOT} OR "$ENV{KILNWARE_ROOT}" STREQUAL "")
    message(FATAL_ERROR "KILNWARE_ROOT must be set to install Catalyst and bootstrap")
endif()
string(STRIP "$ENV{KILNWARE_ROOT}" KILNWARE_INSTALL_PREFIX)
file(TO_CMAKE_PATH "${KILNWARE_INSTALL_PREFIX}" KILNWARE_INSTALL_PREFIX)
set(CMAKE_INSTALL_PREFIX "${KILNWARE_INSTALL_PREFIX}" CACHE PATH "Catalyst install prefix" FORCE)

set(CATALYST_INSTALL_BINDIR "bin" CACHE STRING "Catalyst runtime install directory")
install(TARGETS bootstrap
    RUNTIME DESTINATION "${CATALYST_INSTALL_BINDIR}"
    COMPONENT bootstrap)
install(PROGRAMS "${CATALYST_OUTPUT}"
    DESTINATION "${CATALYST_INSTALL_BINDIR}"
    COMPONENT Catalyst)

add_custom_target(install-bootstrap
    COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_BINARY_DIR}" --component bootstrap --config "$<CONFIG>"
    DEPENDS bootstrap
    VERBATIM
    COMMENT "Installing bootstrap to KILNWARE_ROOT/bin")

# Bundle vcpkg runtime DLLs when the install tree is available. This keeps
# ordinary local builds and installs independent of Kilnware's deployment tree.
if(DEFINED ENV{VCPKG_ROOT} AND DEFINED VCPKG_TARGET_TRIPLET)
    file(TO_CMAKE_PATH "$ENV{VCPKG_ROOT}" CATALYST_VCPKG_ROOT)
    foreach(CATALYST_COMPONENT IN ITEMS bootstrap Catalyst)
        install(DIRECTORY "${CATALYST_VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/debug/bin/"
            DESTINATION "${CATALYST_INSTALL_BINDIR}" COMPONENT "${CATALYST_COMPONENT}" CONFIGURATIONS Debug OPTIONAL
            FILES_MATCHING PATTERN "*.dll")
        install(DIRECTORY "${CATALYST_VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/bin/"
            DESTINATION "${CATALYST_INSTALL_BINDIR}" COMPONENT "${CATALYST_COMPONENT}" CONFIGURATIONS Release RelWithDebInfo MinSizeRel OPTIONAL
            FILES_MATCHING PATTERN "*.dll")
    endforeach()
endif()
