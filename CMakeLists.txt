cmake_minimum_required(VERSION 3.25)

project(Catalyst VERSION 0.2 LANGUAGES CXX)

find_package(LLVM CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
if(MSVC)
    find_package(LLD CONFIG REQUIRED)
endif()

llvm_map_components_to_libnames(CATALYST_LLVM_LIBS core bitreader bitwriter native support targetparser)

add_executable(Catalyst
    "bootstrap/main.cpp"
    "bootstrap/backend/llvm/backend.cpp"
    "bootstrap/backend/llvm/lowering.cpp"
    "bootstrap/backend/llvm/string_literals.cpp"
    "bootstrap/backend/llvm/types.cpp"
    "bootstrap/core/arena_allocator.cpp"
    "bootstrap/core/string_interner.cpp"
    "bootstrap/core/trie.cpp"
    "bootstrap/frontend/lexer.cpp"
    "bootstrap/intermediate/parser.cpp"
)

set(CINNABAR_BOOTSTRAP_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cinnabar-bootstrap${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(
    OUTPUT "${CINNABAR_BOOTSTRAP_OUTPUT}"
    COMMAND "$<TARGET_FILE:Catalyst>" "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cb" -o "${CINNABAR_BOOTSTRAP_OUTPUT}"
    DEPENDS Catalyst "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cb"
    VERBATIM
    COMMENT "Compiling the Cinnabar bootstrap entry point"
)
add_custom_target(CinnabarBootstrap DEPENDS "${CINNABAR_BOOTSTRAP_OUTPUT}")

target_compile_features(Catalyst PRIVATE cxx_std_23)
target_include_directories(Catalyst PRIVATE "bootstrap")
target_include_directories(Catalyst SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFINITION_FLAGS NATIVE_COMMAND "${LLVM_DEFINITIONS}")
target_compile_options(Catalyst PRIVATE ${LLVM_DEFINITION_FLAGS})

if(MSVC)
    target_compile_options(Catalyst PRIVATE /bigobj)
    target_include_directories(Catalyst SYSTEM PRIVATE ${LLD_INCLUDE_DIRS})
target_link_libraries(Catalyst PRIVATE CLI11::CLI11 ${CATALYST_LLVM_LIBS} lldCOFF lldCommon)
else()
    # Non-MSVC builds use their configured compiler as the platform linker driver.
    file(TO_CMAKE_PATH "${CMAKE_CXX_COMPILER}" CATALYST_LINKER_DRIVER_PATH)
    target_compile_definitions(Catalyst PRIVATE "CATALYST_LINKER_DRIVER=\"${CATALYST_LINKER_DRIVER_PATH}\"")
    target_link_libraries(Catalyst PRIVATE CLI11::CLI11 ${CATALYST_LLVM_LIBS})
endif()

set(CATALYST_INSTALL_BINDIR "bin" CACHE STRING "Catalyst runtime install directory")
install(TARGETS Catalyst RUNTIME DESTINATION "${CATALYST_INSTALL_BINDIR}")

# Bundle vcpkg runtime DLLs when the install tree is available. This keeps
# ordinary local builds and installs independent of Kilnware's deployment tree.
if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    install(DIRECTORY "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug/bin/"
        DESTINATION "${CATALYST_INSTALL_BINDIR}" CONFIGURATIONS Debug OPTIONAL
        FILES_MATCHING PATTERN "*.dll")
    install(DIRECTORY "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/"
        DESTINATION "${CATALYST_INSTALL_BINDIR}" CONFIGURATIONS Release RelWithDebInfo MinSizeRel OPTIONAL
        FILES_MATCHING PATTERN "*.dll")
endif()
