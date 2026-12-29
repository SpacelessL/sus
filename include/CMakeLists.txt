add_library(sus
	sus/internal/mpsc_queue.hpp
	sus/core/macro.hpp
	sus/core/reflect.hpp
	sus/core/enum.hpp
	sus/core/misc.hpp
	sus/core/scope_guard.hpp
	sus/core/any.hpp
	sus/core/any.cpp
	sus/platform/platform.hpp
	sus/time/time.hpp
	sus/time/time.cpp
	sus/time/rate_limit.hpp
	sus/time/stop_watch.hpp
	sus/math/math.hpp
	sus/math/random.hpp
	sus/io/io.hpp
	sus/io/io.cpp
	sus/io/any_stream.hpp
	sus/io/console.hpp
	sus/io/console.cpp
	sus/io/progress_bar.hpp
	sus/io/progress_bar.cpp
	sus/io/table.hpp
	sus/io/table.cpp
	sus/diag/debug.hpp
	sus/diag/debug.cpp
	sus/diag/logging.hpp
	sus/diag/logging.cpp
	sus/diag/crash.hpp
	sus/diag/crash.cpp
	sus/serialize.hpp
	sus/serialize/core.hpp
	sus/serialize/schema.hpp
	sus/serialize/binary.hpp
	sus/serialize/json.hpp
	sus/serialize/text.hpp
	sus/serialize/pipeline.hpp
	sus/serialize/cli.hpp
	sus/serialize/arguments.hpp
	sus/testing/benchmark.hpp
	sus/testing/test.hpp
	sus/testing/test.cpp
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