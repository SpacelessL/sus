cmake_minimum_required(VERSION 3.25)
project(sus VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SUS_ENABLE_AUTO_FORMATTER "Enable automatic std::formatter for all reflected structs" OFF)
option(SUS_BUILD_TESTS "Build sus test suite" ${PROJECT_IS_TOP_LEVEL})
option(SUS_INSTALL "Generate install target" ${PROJECT_IS_TOP_LEVEL})

add_subdirectory(include)

if(SUS_BUILD_TESTS)
	enable_testing()
	add_subdirectory(test)
endif()

if(SUS_INSTALL)
	include(GNUInstallDirs)
	include(CMakePackageConfigHelpers)

	install(TARGETS sus
		EXPORT susTargets
		ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
		LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
		RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
	)

	install(FILES include/sus.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
	install(DIRECTORY include/sus
		DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
		FILES_MATCHING PATTERN "*.hpp"
		PATTERN "platform" EXCLUDE
	)

	install(EXPORT susTargets
		FILE susTargets.cmake
		NAMESPACE sus::
		DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sus
	)

	configure_package_config_file(
		"${CMAKE_CURRENT_SOURCE_DIR}/cmake/susConfig.cmake.in"
		"${CMAKE_CURRENT_BINARY_DIR}/susConfig.cmake"
		INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sus
	)

	write_basic_package_version_file(
		"${CMAKE_CURRENT_BINARY_DIR}/susConfigVersion.cmake"
		VERSION ${PROJECT_VERSION}
		COMPATIBILITY SameMajorVersion
	)

	install(FILES
		"${CMAKE_CURRENT_BINARY_DIR}/susConfig.cmake"
		"${CMAKE_CURRENT_BINARY_DIR}/susConfigVersion.cmake"
		DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sus
	)
endif()
