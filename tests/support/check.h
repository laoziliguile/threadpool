// 共享断言辅助：场景式测试用它累计失败次数，进程退出码非 0 即视为测试失败。
// 想换成 doctest/Catch2 时，只需要把 check()/tp_test_summary() 换成对应框架的断言与 main。
#pragma once

#include <cstdio>

inline int& tp_failure_count()
{
	static int count = 0;
	return count;
}

inline void check(bool ok, const char* msg)
{
	std::printf(ok ? "ok: %s\n" : "FAIL: %s\n", msg);
	if (!ok)
		++tp_failure_count();
}

inline int tp_test_summary(const char* suite)
{
	if (tp_failure_count() == 0)
	{
		std::printf("%s OK\n", suite);
		return 0;
	}
	std::printf("%s FAILED: %d failed\n", suite, tp_failure_count());
	return 1;
}
