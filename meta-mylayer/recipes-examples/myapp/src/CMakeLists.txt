cmake_minimum_required(VERSION 3.10)
project(myapp LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_executable(myapp main.c)

install(TARGETS myapp DESTINATION bin)