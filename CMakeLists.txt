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

if(MSVC)
    set(CATALYST_MSVC_LIBRARY_DIRECTORIES "")

    get_filename_component(msvc_compiler_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(msvc_target_architecture "${msvc_compiler_directory}" NAME)

    if(msvc_target_architecture MATCHES "^(x86|x64|arm|arm64|arm64ec)$")
        get_filename_component(msvc_host_directory "${msvc_compiler_directory}" DIRECTORY)
        get_filename_component(msvc_bin_directory "${msvc_host_directory}" DIRECTORY)
        get_filename_component(msvc_toolset_directory "${msvc_bin_directory}" DIRECTORY)

        set(msvc_crt_directory "${msvc_toolset_directory}/lib/${msvc_target_architecture}")
        if(EXISTS "${msvc_crt_directory}/libcmt.lib")
            file(TO_CMAKE_PATH "${msvc_crt_directory}" normalized_msvc_crt_directory)
            string(APPEND CATALYST_MSVC_LIBRARY_DIRECTORIES "${normalized_msvc_crt_directory}")
        endif()
    endif()

    foreach(library_directory IN LISTS CMAKE_CXX_IMPLICIT_LINK_DIRECTORIES)
        file(TO_CMAKE_PATH "${library_directory}" normalized_library_directory)

        if(CATALYST_MSVC_LIBRARY_DIRECTORIES)
            string(APPEND CATALYST_MSVC_LIBRARY_DIRECTORIES "|")
        endif()

        string(APPEND CATALYST_MSVC_LIBRARY_DIRECTORIES "${normalized_library_directory}")
    endforeach()

    target_compile_definitions(Catalyst PRIVATE
        "CATALYST_MSVC_LIBRARY_DIRECTORIES=\"${CATALYST_MSVC_LIBRARY_DIRECTORIES}\"")
endif()

target_link_libraries(Catalyst PRIVATE ${CATALYST_LLVM_LIBS})
