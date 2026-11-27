// C 系列（并发与计数）回归测试：析构排空、启动前后 submit/setter、cached 增长与回收、并发提交+析构
#include <threadpool/threadpool.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

#include "support/check.h"

using namespace std;
using namespace std::chrono;

int main()
{
	// 1. 析构会把队列里没来得及跑的任务全部执行完（调用方的 future 不会永远不 ready）
	{
		vector<future<int>> fs;
		{
			ThreadPool pool;
			pool.setTaskQueMaxThreshHold(128);
			pool.start(2);
			for (int i = 0; i < 10; i++)
				fs.push_back(pool.submitTask([](int x) {
					this_thread::sleep_for(milliseconds(30));
					return x * x;
				}, i));
		}
		int sum = 0;
		bool ok = true;
		for (auto& f : fs)
		{
			try { sum += f.get(); }
			catch (...) { ok = false; }
		}
		check(ok && sum == 285, "dtor drains queued tasks (sum of squares 0..9)");
	}

	// 2. 未启动时提交任务必须抛异常，启动后正常
	{
		ThreadPool pool;
		bool threw = false;
		try { auto f = pool.submitTask([]() { return 1; }); (void)f; }
		catch (const runtime_error&) { threw = true; }
		check(threw, "submit before start throws runtime_error");

		pool.start(1);
		auto f = pool.submitTask([]() { return 42; });
		check(f.get() == 42, "submit after start works");
	}

	// 3. 启动后调用 setter 抛 logic_error（原来是静默失效）
	{
		ThreadPool pool;
		pool.setMode(PoolMode::MODE_CACHED);
		pool.setTaskQueMaxThreshHold(64);
		pool.setThreadSizeThreshHold(8);
		pool.start(1);
		bool a = false, b = false, c = false;
		try { pool.setMode(PoolMode::MODE_FIXED); } catch (const logic_error&) { a = true; }
		try { pool.setTaskQueMaxThreshHold(8); } catch (const logic_error&) { b = true; }
		try { pool.setThreadSizeThreshHold(4); } catch (const logic_error&) { c = true; }
		check(a && b && c, "setters throw logic_error after start");
	}

	// 4. cached 模式按需增长：单线程跑 8 个 300ms 任务要 2.4s，增长后应明显更快
	{
		ThreadPool pool;
		pool.setMode(PoolMode::MODE_CACHED);
		pool.setTaskQueMaxThreshHold(64);
		pool.setThreadSizeThreshHold(8);
		pool.start(1);
		auto t0 = steady_clock::now();
		vector<future<int>> fs;
		for (int i = 0; i < 8; i++)
			fs.push_back(pool.submitTask([]() {
				this_thread::sleep_for(milliseconds(300));
				return 1;
			}));
		int total = 0;
		for (auto& f : fs) total += f.get();
		auto ms = duration_cast<milliseconds>(steady_clock::now() - t0).count();
		printf("cached burst: %lld ms, total=%d\n", (long long)ms, total);
		check(total == 8 && ms < 1500, "cached mode grows threads on demand");
	}

	// 5. cached 模式空闲线程会被回收，回收后还能继续提交任务，析构不挂
	{
		auto t0 = steady_clock::now();
		{
			ThreadPool pool;
			pool.setMode(PoolMode::MODE_CACHED);
			pool.setTaskQueMaxThreshHold(64);
			pool.setThreadSizeThreshHold(8);
			pool.start(1);
			vector<future<int>> fs;
			for (int i = 0; i < 6; i++)
				fs.push_back(pool.submitTask([]() {
					this_thread::sleep_for(milliseconds(200));
					return 2;
				}));
			for (auto& f : fs) (void)f.get();

			this_thread::sleep_for(milliseconds(1600)); // 让多余的线程走到回收分支
			auto f = pool.submitTask([]() { return 7; });
			check(f.get() == 7, "pool still works after idle reaping");
		}
		auto ms = duration_cast<milliseconds>(steady_clock::now() - t0).count();
		printf("reap cycle total: %lld ms\n", (long long)ms);
		check(ms < 5000, "dtor after reaping finishes quickly (no hang)");
	}

	// 6. 多线程狂提交、停了再析构：不能崩、不能挂，已接收的任务必须全部执行
	{
		atomic_int ran(0), accepted(0), rejected(0);
		atomic_bool stop(false);
		auto pool = make_unique<ThreadPool>();
		pool->setTaskQueMaxThreshHold(256);
		pool->start(2);

		vector<thread> subs;
		for (int t = 0; t < 4; t++)
			subs.emplace_back([&]() {
				while (!stop.load())
				{
					try
					{
						pool->submitTask([&]() { ran++; });
						accepted++;
					}
					catch (const exception&)
					{
						rejected++; // 队列满时提交会抛异常（正常路径下基本为 0）
						break;
					}
				}
			});

		this_thread::sleep_for(milliseconds(150));
		stop = true;
		// 先等所有提交线程退出，再析构。
		// 反过来做（边提交边 reset）是对 unique_ptr 本身的读写竞争，而且对象销毁后还在
		// 调成员函数是 UB —— 线程池不承诺支持"析构与 submitTask 并发"，GCC 15 的 TSan
		// 会直接把这种写法报成 data race（见 tests/tsan/README.md）。
		for (auto& th : subs) th.join();
		pool.reset(); // 析构：等 worker 把队列排空后退出，已接收的任务必须全部执行

		printf("stress: accepted=%d rejected=%d ran=%d\n",
			accepted.load(), rejected.load(), ran.load());
		check(accepted.load() == ran.load(), "every accepted task ran (no dropped task)");
	}

	// 7. P0 回归：重复 start 不挂、重建线程池不崩
	{
		{
			ThreadPool pool;
			pool.start(2);
			pool.start(2);
			pool.start(3);
			auto f = pool.submitTask([]() { return 5; });
			check(f.get() == 5, "double start no hang, pool still usable");
		}
		{
			ThreadPool a;
			a.start(2);
			auto f1 = a.submitTask([]() { return 11; });
			ThreadPool b;
			b.start(2);
			auto f2 = b.submitTask([]() { return 12; });
			check(f1.get() == 11 && f2.get() == 12, "two pools alive at once");
		}
	}

	return tp_test_summary("C SERIES");
}
