cmake_minimum_required(VERSION 3.20)

project(threadpool
	VERSION 0.10.0
	DESCRIPTION "A small header-only C++17 thread pool (fixed / cached modes, futures, task groups, graceful shutdown, pause/resume)"
	LANGUAGES CXX)

include(GNUInstallDirs)

option(THREADPOOL_BUILD_TESTS "Build the test suite" ON)
option(THREADPOOL_BUILD_EXAMPLES "Build the examples" ON)
option(THREADPOOL_TSAN "Build with ThreadSanitizer (GCC / Clang on Linux)" OFF)

# ---------------------------------------------------------------------------
# 库本体：header-only，所以是一个 INTERFACE 目标。
# 使用者：target_link_libraries(myapp PRIVATE threadpool::threadpool)
# 安装之后：find_package(threadpool CONFIG REQUIRED)
# ---------------------------------------------------------------------------
add_library(threadpool INTERFACE)
add_library(threadpool::threadpool ALIAS threadpool)

target_compile_features(threadpool INTERFACE cxx_std_17)
target_include_directories(threadpool INTERFACE
	$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
	$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

find_package(Threads REQUIRED)
target_link_libraries(threadpool INTERFACE Threads::Threads)

if(MSVC)
	add_compile_options(/W4)
else()
	add_compile_options(-Wall -Wextra)
endif()

if(THREADPOOL_TSAN)
	if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
		message(FATAL_ERROR "THREADPOOL_TSAN 需要 GCC 或 Clang（MSVC 没有 TSan）")
	endif()
	add_compile_options(-fsanitize=thread -g -O1 -fno-omit-frame-pointer)
	add_link_options(-fsanitize=thread)
endif()

if(THREADPOOL_BUILD_EXAMPLES)
	add_subdirectory(examples)
endif()

if(THREADPOOL_BUILD_TESTS)
	enable_testing()
	add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# 安装规则 + CMake 包配置（让别的项目能 find_package(threadpool)）
# ---------------------------------------------------------------------------
install(TARGETS threadpool EXPORT threadpoolTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT threadpoolTargets
	NAMESPACE threadpool::
	FILE threadpoolTargets.cmake
	DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/threadpool)

include(CMakePackageConfigHelpers)

write_basic_package_version_file(
	${CMAKE_CURRENT_BINARY_DIR}/threadpoolConfigVersion.cmake
	VERSION ${PROJECT_VERSION}
	COMPATIBILITY SameMajorVersion)

configure_package_config_file(
	${CMAKE_CURRENT_SOURCE_DIR}/cmake/threadpoolConfig.cmake.in
	${CMAKE_CURRENT_BINARY_DIR}/threadpoolConfig.cmake
	INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/threadpool)

install(FILES
	${CMAKE_CURRENT_BINARY_DIR}/threadpoolConfig.cmake
	${CMAKE_CURRENT_BINARY_DIR}/threadpoolConfigVersion.cmake
	DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/threadpool)
