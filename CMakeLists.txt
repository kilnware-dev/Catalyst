cmake_minimum_required(VERSION 3.30)


project("catalyst")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)


find_package("yaml-cpp" CONFIG REQUIRED)
find_package("asio" CONFIG REQUIRED)


find_package("LLVM" CONFIG REQUIRED)
find_program(CATALYST_CLANG_EXECUTABLE NAMES clang HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH REQUIRED)
include_directories(${LLVM_INCLUDE_DIRS})
separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
add_definitions(${LLVM_DEFINITIONS_LIST})
llvm_map_components_to_libnames(llvm_libs 
	Analysis
	Core
	ExecutionEngine 
	InstCombine
	Object
	OrcJIT
	RuntimeDyld
	ScalarOpts
	Support
	native
)

add_executable(${PROJECT_NAME})

if (MSVC)
	set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT ${PROJECT_NAME})
	target_compile_options(${PROJECT_NAME} PRIVATE 
		/W3 # high warning level
		/MP # multithreaded build
		/WX # warnings as errors
	)
endif()


target_sources(${PROJECT_NAME} PRIVATE 
	"src/main.cpp"
	"src/frontend/symbols/arena.cpp"
	"src/frontend/parser/parse_error.cpp"
	"src/frontend/parser/function.cpp"
	"src/frontend/types.cpp"
	"src/frontend/lexer/lex.cpp"
	"src/frontend/symbols/string_interner.cpp"
	"src/frontend/lexer/token.cpp"
	"src/server/interface.cpp"
	"src/server/process.cpp"
	"src/compiler/discovery.cpp"
	"src/compiler/program.cpp"
	"src/compiler/functions.cpp"
	"src/backend/llvm.cpp"
	"src/compiler/diagnostic.cpp"
	"src/compiler/config.cpp"
	"src/compiler/project.cpp")

target_include_directories(${PROJECT_NAME} PUBLIC "src")
target_compile_definitions(${PROJECT_NAME} PRIVATE "CATALYST_CLANG_EXECUTABLE=\"${CATALYST_CLANG_EXECUTABLE}\"")
target_link_libraries(${PROJECT_NAME} PRIVATE ${llvm_libs} yaml-cpp::yaml-cpp asio::asio)

if(DEFINED ENV{KILNWARE_BIN_ROOT} AND NOT "$ENV{KILNWARE_BIN_ROOT}" STREQUAL "")
	file(TO_CMAKE_PATH "$ENV{KILNWARE_BIN_ROOT}" _env_bin_root)
	set(BIN_ROOT "${_env_bin_root}" CACHE PATH "Directory where built executables are installed")
else()
	set(BIN_ROOT "C:/kilnware/bin" CACHE PATH "Directory where built executables are installed")
endif()

install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION "${BIN_ROOT}")

install(IMPORTED_RUNTIME_ARTIFACTS yaml-cpp::yaml-cpp
    RUNTIME DESTINATION "${BIN_ROOT}"
)
