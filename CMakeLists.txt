cmake_minimum_required(VERSION 3.25)
project(sus LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SUS_ENABLE_AUTO_FORMATTER "Enable automatic std::formatter for all reflected structs" OFF)
option(SUS_BUILD_TESTS "Build sus test suite" ON)

add_subdirectory(include)

if(SUS_BUILD_TESTS)
	enable_testing()
	add_subdirectory(test)
endif()
