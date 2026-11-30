// parallel_for() / wait_all() 的行为测试
#include <threadpool/threadpool.h>

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "support/check.h"

using namespace std;
using namespace std::chrono;

int main()
{
	// 1. 基本正确性：每个下标恰好执行一次
	{
		ThreadPool pool;
		pool.start(4);
		vector<atomic<int>> hits(1000);
		for (auto& h : hits)
			h.store(0);
		pool.parallel_for(0, 1000, [&hits](int i) { hits[i]++; });
		bool ok = true;
		for (auto& h : hits)
			if (h.load() != 1)
				ok = false;
		check(ok, "parallel_for: every index runs exactly once");
	}

	// 2. 空区间 / 逆序区间：不做任何事，立即返回
	{
		ThreadPool pool;
		pool.start(2);
		atomic<int> calls(0);
		pool.parallel_for(5, 5, [&calls](int) { calls++; });
		pool.parallel_for(9, 3, [&calls](int) { calls++; });
		check(calls.load() == 0, "parallel_for: empty and reversed ranges do nothing");
	}

	// 3. 显式 chunkSize 只影响分块，不影响结果
	{
		ThreadPool pool;
		pool.start(2);
		atomic<long long> sum(0);
		pool.parallel_for(1, 101, [&sum](int i) { sum += i; }, 7);
		check(sum.load() == 5050, "parallel_for: explicit chunk size gives exact sum");
	}

	// 4. 异常传播：第一个异常被重新抛出；抛异常的那块提前结束，其余块照常跑完
	{
		ThreadPool pool;
		pool.start(2);
		atomic<int> done(0);
		bool caught = false;
		string message;
		try
		{
			pool.parallel_for(0, 64, [&done](int i) {
				if (i == 13)
					throw runtime_error("boom at 13");
				done++;
				}, 4);
		}
		catch (const runtime_error& e)
		{
			caught = true;
			message = e.what();
		}
		check(caught && message == "boom at 13", "parallel_for: exception is rethrown");
		// 16 块 × 4 个下标；抛异常那块只跑完 12，因此执行了 15 × 4 + 1 = 61 次
		check(done.load() == 61, "parallel_for: other blocks finish before rethrow");
	}

	// 5. wait_all：全部 future 完成后再取结果
	{
		ThreadPool pool;
		pool.start(3);
		auto f1 = pool.submitTask([] {
			this_thread::sleep_for(milliseconds(30));
			return 1;
			});
		auto f2 = pool.submitTask([] {
			this_thread::sleep_for(milliseconds(60));
			return 2;
			});
		ThreadPool::wait_all(f1, f2);
		check(f1.get() + f2.get() == 3, "wait_all: every future is ready");
	}

	// 6. cached 模式（线程按需增长/回收）下同样可用
	{
		ThreadPool pool;
		pool.setMode(PoolMode::MODE_CACHED);
		pool.start(1);
		atomic<long long> sum(0);
		pool.parallel_for(0, 2000, [&sum](int i) { sum += i; });
		check(sum.load() == 1999LL * 2000 / 2, "parallel_for: works in cached mode");
	}

	// 7. 大区间自动分块，结果必须精确
	{
		ThreadPool pool;
		pool.start(4);
		atomic<long long> sum(0);
		pool.parallel_for(0, 100000, [&sum](int i) { sum += i; });
		check(sum.load() == 99999LL * 100000 / 2, "parallel_for: large range gives exact sum");
	}

	// 8. 池子没启动：把 submitTask 的异常透出来
	{
		ThreadPool pool;
		bool caught = false;
		string message;
		try
		{
			pool.parallel_for(0, 10, [](int) {});
		}
		catch (const runtime_error& e)
		{
			caught = true;
			message = e.what();
		}
		check(caught && message == "submitTask: thread pool is not running",
			"parallel_for: throws when the pool is not running");
	}

	// 9. 分块边界：区间长度不能被块大小整除时，最后一块只处理到 end
	{
		ThreadPool pool;
		pool.start(2);
		vector<int> seen(23, 0);
		pool.parallel_for(0, 23, [&seen](int i) { seen[i]++; }, 5);
		bool ok = true;
		for (int v : seen)
			if (v != 1)
				ok = false;
		check(ok, "parallel_for: last partial chunk stops at end");
	}

	return tp_test_summary("PARALLEL FOR");
}
