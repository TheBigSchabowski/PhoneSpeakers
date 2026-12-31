cmake_minimum_required(VERSION 3.22.1)
project(phonespeakers CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(oboe REQUIRED CONFIG)
add_library(phonespeakers SHARED player.cpp)
# DriftSink.h and NetProtocol.h are shared with the Mac.
target_include_directories(phonespeakers PRIVATE ${CMAKE_SOURCE_DIR}/../../../../../core)
target_compile_options(phonespeakers PRIVATE -O2 -ffast-math -Wall -Wextra)
target_link_libraries(phonespeakers oboe::oboe log)
