# 场景式回归测试：每个可执行文件跑完自己那组用例，退出码非 0 即失败。
add_executable(c_series_test c_series_test.cpp)
add_executable(d_series_test d_series_test.cpp)
add_executable(b56_types_test b56_types_test.cpp b56_types_lib.cpp)
add_executable(p0_lifecycle_test p0_lifecycle_test.cpp)
add_executable(lifecycle_api_test lifecycle_api_test.cpp)
add_executable(parallel_for_test parallel_for_test.cpp)
add_executable(task_group_test task_group_test.cpp)
add_executable(pause_resume_test pause_resume_test.cpp)
add_executable(shutdown_policy_test shutdown_policy_test.cpp)
add_executable(stats_test stats_test.cpp)
add_executable(resize_test resize_test.cpp)
add_executable(auto_tune_test auto_tune_test.cpp)

foreach(target IN ITEMS c_series_test d_series_test b56_types_test p0_lifecycle_test lifecycle_api_test parallel_for_test task_group_test pause_resume_test shutdown_policy_test stats_test resize_test auto_tune_test)
	target_link_libraries(${target} PRIVATE threadpool::threadpool)
	target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
endforeach()

add_test(NAME c_series COMMAND c_series_test)
add_test(NAME d_series COMMAND d_series_test)
add_test(NAME b56_types COMMAND b56_types_test)
add_test(NAME lifecycle_api COMMAND lifecycle_api_test)
add_test(NAME parallel_for COMMAND parallel_for_test)
add_test(NAME task_group COMMAND task_group_test)
add_test(NAME pause_resume COMMAND pause_resume_test)
add_test(NAME shutdown_policy COMMAND shutdown_policy_test)
add_test(NAME stats COMMAND stats_test)
add_test(NAME resize COMMAND resize_test)
add_test(NAME auto_tune COMMAND auto_tune_test)

# p0 的四个场景各自是独立的进程行为测试（重复 start、重启池、start(0)、队列满），
# 拆成四个 CTest 用例，任何一个挂死都会被 TIMEOUT 抓住而不是拖住整包。
foreach(mode IN ITEMS restart double start0 full)
	add_test(NAME p0_${mode} COMMAND p0_lifecycle_test ${mode})
	set_tests_properties(p0_${mode} PROPERTIES TIMEOUT 60)
endforeach()

set_tests_properties(c_series d_series b56_types lifecycle_api parallel_for task_group pause_resume shutdown_policy stats resize auto_tune PROPERTIES TIMEOUT 120 LABELS "integration")

if(TARGET threadpool_demo)
	add_test(NAME demo COMMAND threadpool_demo)
	set_tests_properties(demo PROPERTIES TIMEOUT 60 PASS_REGULAR_EXPRESSION "demo ok" LABELS "smoke")
endif()
