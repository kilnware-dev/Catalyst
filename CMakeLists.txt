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

if(NOT DEFINED ENV{KILNWARE_ROOT} OR "$ENV{KILNWARE_ROOT}" STREQUAL "")
    message(FATAL_ERROR "KILNWARE_ROOT must be set before configuring Catalyst")
endif()
set(KILNWARE_BIN "$ENV{KILNWARE_ROOT}/bin")

install(TARGETS Catalyst RUNTIME DESTINATION "${KILNWARE_BIN}")
install(DIRECTORY "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug/bin/"
    DESTINATION "${KILNWARE_BIN}"
    CONFIGURATIONS Debug
    FILES_MATCHING PATTERN "*.dll")
install(DIRECTORY "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/"
    DESTINATION "${KILNWARE_BIN}"
    CONFIGURATIONS Release RelWithDebInfo MinSizeRel
    FILES_MATCHING PATTERN "*.dll")
