add_library(sus
	sus/internal/mpsc_queue.hpp
	sus/arguments.hpp
	sus/reflect.hpp
	sus/misc.hpp
	sus/benchmark.hpp
	sus/platform.hpp
	sus/io.hpp
	sus/io.cpp
	sus/console.hpp
	sus/console.cpp
	sus/table.hpp
	sus/table.cpp
	sus/logging.hpp
	sus/logging.cpp
	sus/crash.hpp
	sus/crash.cpp
	sus/debug.hpp
	sus/debug.cpp
	sus/enum.hpp
	sus/serialize.hpp
	sus/serialize/core.hpp
	sus/serialize/schema.hpp
	sus/serialize/binary.hpp
	sus/serialize/json.hpp
	sus/serialize/text.hpp
	sus/serialize/pipeline.hpp
	sus/serialize/cli.hpp
	sus/any_of.hpp
	sus/any.hpp
	sus/any.cpp
	sus/macro.hpp
	sus/math.hpp
	sus/random.hpp
	sus/rate_limit.hpp
	sus/scope_guard.hpp
	sus/stop_watch.hpp
	sus/time.hpp
	sus/time.cpp
	sus/progress_bar.hpp
	sus/progress_bar.cpp
	sus/test.hpp
	sus/test.cpp
	sus.hpp
	sus.cpp
)

add_library(sus::sus ALIAS sus)
set_target_properties(sus PROPERTIES LINKER_LANGUAGE CXX)
target_include_directories(sus PUBLIC
	$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
	$<INSTALL_INTERFACE:include>
)

if(SUS_ENABLE_AUTO_FORMATTER)
	target_compile_definitions(sus PUBLIC SUS_ENABLE_AUTO_FORMATTER)
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
	target_compile_options(sus PUBLIC -std=c++26 -freflection)
	target_link_libraries(sus PUBLIC stdc++exp)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
	target_compile_options(sus PUBLIC -std=c++26 -freflection)
elseif(MSVC)
	target_compile_options(sus PUBLIC /Zc:preprocessor)
endif()

if(WIN32)
	target_sources(sus PRIVATE
		sus/platform/io_windows.cpp
		sus/platform/sys_windows.cpp
		sus/platform/crash_windows.cpp
	)
	target_link_libraries(sus PRIVATE dbghelp)
else()
	target_sources(sus PRIVATE
		sus/platform/io_unix.cpp
		sus/platform/sys_unix.cpp
		sus/platform/crash_unix.cpp
	)
endif()