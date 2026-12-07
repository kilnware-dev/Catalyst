cmake_minimum_required(VERSION 3.20.0)


set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)

project("Catalyst" VERSION 0.1)

add_executable(${PROJECT_NAME} src/main.cpp)