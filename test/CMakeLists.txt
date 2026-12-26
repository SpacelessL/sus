add_executable(sus_test
	test.cpp
	tu_log_only.cpp
)
target_link_libraries(sus_test PRIVATE sus)

add_test(NAME sus_unit_tests COMMAND sus_test)
add_test(NAME sus_crash_segv COMMAND sus_test --run-crash-segv)
add_test(NAME sus_crash_terminate COMMAND sus_test --run-crash-terminate)
