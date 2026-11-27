add_executable(threadpool_demo demo.cpp)
target_link_libraries(threadpool_demo PRIVATE threadpool::threadpool)

# MinGW 下显式指定源码/执行字符集，保证中文输出不乱码（MSVC 用 /utf-8）
if(MINGW)
	target_compile_options(threadpool_demo PRIVATE -finput-charset=UTF-8 -fexec-charset=UTF-8)
elseif(MSVC)
	target_compile_options(threadpool_demo PRIVATE /utf-8)
endif()
