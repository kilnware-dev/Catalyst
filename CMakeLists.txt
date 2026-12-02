cmake_minimum_required(VERSION 3.30)

project(catalyst LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(${PROJECT_NAME}
"bootstrap/main.cpp"
)

find_package("LLVM" CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)

target_include_directories(${PROJECT_NAME} PRIVATE ${LLVM_INCLUDE_DIRS})
target_link_libraries(${PROJECT_NAME} PRIVATE LLVM-C CLI11::CLI11)
