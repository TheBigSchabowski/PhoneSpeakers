cmake_minimum_required(VERSION 3.22.1)
project(phonespeakers C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(oboe REQUIRED CONFIG)
set(SHARED_CODE ${CMAKE_SOURCE_DIR}/../../../../..)
add_library(phonespeakers SHARED player.cpp ${SHARED_CODE}/third_party/monocypher/monocypher.c)
# core/ is shared with the computers.
target_include_directories(phonespeakers PRIVATE ${SHARED_CODE}/core)
target_compile_options(phonespeakers PRIVATE -O2 -ffast-math -Wall -Wextra)
target_link_libraries(phonespeakers oboe::oboe log)
