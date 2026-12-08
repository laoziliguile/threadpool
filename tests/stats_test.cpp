// 运行统计（ThreadPoolStats）的行为测试
#include <threadpool/threadpool.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "support/check.h"

using namespace std;
using namespace std::chrono;

namespace
{
	template <typename Pred>
	void wait_until(Pred pred, int timeout_ms = 5000)
	{
		auto deadline = steady_clock::now() + milliseconds(timeout_ms);
		while (!pred() && steady_clock::now() < deadline)
			this_thread::sleep_for(milliseconds(1));
	}

	// 一扇"闸门"：任务调 wait() 卡住，测试线程调 release() 放行，
	// 用来制造"任务确实在运行中"的稳定状态，而不是靠 sleep 猜时序。
	struct Gate
	{
		mutex mtx;
		condition_variable cv;
		bool open = false;

		void release()
		{
			{
				lock_guard<mutex> lock(mtx);
				open = true;
			}
			cv.notify_all();
		}

		void wait()
		{
			unique_lock<mutex> lock(mtx);
			cv.wait(lock, [this] { return open; });
		}
	};
}

int main()
{
	// 1. 还没启动：所有计数为 0，isRunning / isPaused 都是 false
	{
		ThreadPool pool;
		ThreadPoolStats s = pool.stats();
		check(s.queuedTasks == 0 && s.runningTasks == 0 && s.idleThreads == 0,
			"未启动：队列/运行/空闲计数都是 0");
		check(s.totalThreads == 0 && s.completedTasks == 0, "未启动：线程数/完成任务数都是 0");
		check(!s.isRunning && !s.isPaused, "未启动：isRunning=false，isPaused=false");
	}

	// 2. 启动后：线程数等于初始线程数，空闲数等于线程数
	{
		ThreadPool pool;
		pool.start(3);
		ThreadPoolStats s = pool.stats();
		check(s.isRunning, "启动后 isRunning=true");
		check(s.totalThreads == 3, "启动 3 个线程后 totalThreads=3");
		check(s.idleThreads == 3, "没有任务时 3 个线程全空闲");
		check(s.queuedTasks == 0 && s.runningTasks == 0 && s.completedTasks == 0,
			"启动后队列/运行/完成计数都是 0");
	}

	// 3. 运行中：2 个线程各跑一个任务，另外 2 个任务在队列里等
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(2);

		Gate gate;
		atomic<int> started{ 0 };
		vector<future<int>> fs;
		for (int i = 0; i < 4; i++)
		{
			fs.push_back(pool.submitTask([&gate, &started, i]() {
				++started;
				gate.wait();
				return i;
			}));
		}

		wait_until([&started]() { return started.load() == 2; });
		check(started.load() == 2, "2 个任务已经开跑");

		ThreadPoolStats s = pool.stats();
		check(s.runningTasks == 2, "运行中：runningTasks=2");
		check(s.queuedTasks == 2, "运行中：queuedTasks=2");
		check(s.idleThreads == 0, "运行中：idleThreads=0");
		check(s.completedTasks == 0, "运行中：completedTasks=0");

		gate.release();
		for (auto& f : fs)
			f.get();
		wait_until([&pool]() { return pool.stats().idleThreads == 2; });

		s = pool.stats();
		check(s.runningTasks == 0 && s.queuedTasks == 0, "全部完成后：队列/运行计数归零");
		check(s.idleThreads == 2 && s.totalThreads == 2, "全部完成后：2 个线程回到空闲");
		check(s.completedTasks == 4, "全部完成后：completedTasks=4");
	}

	// 4. 暂停：isPaused=true，提交的任务只入队不执行
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);
		pool.pause();

		ThreadPoolStats s = pool.stats();
		check(s.isPaused, "pause() 后 isPaused=true");

		atomic<bool> ran{ false };
		future<int> f = pool.submitTask([&ran]() {
			ran = true;
			return 7;
		});
		this_thread::sleep_for(milliseconds(100));
		s = pool.stats();
		check(!ran.load(), "暂停中任务没有被执行");
		check(s.queuedTasks == 1 && s.runningTasks == 0, "暂停中：任务停在队列里");

		pool.resume();
		check(f.get() == 7, "resume() 后任务执行并返回 7");
		wait_until([&pool]() { return pool.stats().completedTasks == 1; });
		check(pool.stats().completedTasks == 1, "恢复后 completedTasks=1");
	}

	// 5. cached 模式：线程按需增长，统计跟着变
	{
		ThreadPool pool;
		pool.setMode(PoolMode::MODE_CACHED);
		pool.setTaskQueMaxThreshHold(64);
		pool.setThreadSizeThreshHold(4);
		pool.start(1);

		Gate gate;
		atomic<int> started{ 0 };
		vector<future<void>> fs;
		for (int i = 0; i < 2; i++)
		{
			fs.push_back(pool.submitTask([&gate, &started]() {
				++started;
				gate.wait();
			}));
		}

		wait_until([&started]() { return started.load() == 2; });
		ThreadPoolStats s = pool.stats();
		check(s.totalThreads == 2, "cached 模式：第二个任务到来时线程从 1 涨到 2");
		check(s.runningTasks == 2, "cached 模式：2 个任务同时在跑");

		gate.release();
		for (auto& f : fs)
			f.get();
		wait_until([&pool]() { return pool.stats().completedTasks == 2; });
		check(pool.stats().completedTasks == 2, "cached 模式：completedTasks=2");
	}

	// 6. DISCARD 丢弃的任务不计入 completedTasks
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);

		Gate gate;
		atomic<int> started{ 0 };
		pool.submitTask([&gate, &started]() {
			++started;
			gate.wait();
		});
		wait_until([&started]() { return started.load() == 1; });

		vector<future<int>> queued;
		for (int i = 0; i < 3; i++)
			queued.push_back(pool.submitTask([]() { return 1; }));

		// 运行中的任务还卡在闸门上，队列里的 3 个任务一定是被 DISCARD 丢掉的；
		// 稍后由另一个线程放行，shutdown 才能等到 worker 退出
		thread releaser([&gate]() {
			this_thread::sleep_for(milliseconds(100));
			gate.release();
		});
		pool.shutdown(ShutdownPolicy::DISCARD);
		releaser.join();

		ThreadPoolStats s = pool.stats();
		check(s.completedTasks == 1, "DISCARD：只统计真正执行完的 1 个任务");
		check(s.queuedTasks == 0, "DISCARD：队列已被清空");
		check(!s.isRunning && s.totalThreads == 0, "shutdown 后 isRunning=false，线程全部回收");
	}

	// 7. shutdown 后统计仍然可查，completedTasks 不清零
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(2);
		for (int i = 0; i < 5; i++)
			pool.submitTask([]() { return 1; });
		pool.wait();
		pool.shutdown();

		ThreadPoolStats s = pool.stats();
		check(s.completedTasks == 5, "shutdown 后 completedTasks 保留为 5");
		check(s.totalThreads == 0 && s.idleThreads == 0, "shutdown 后线程计数归零");
		check(!s.isRunning && !s.isPaused, "shutdown 后 isRunning/isPaused 都是 false");
	}

	// 8. completedTasks 单调递增，且等于实际执行完的任务数
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(2);

		bool monotonic = true;
		uint64_t last = 0;
		for (int round = 0; round < 20; round++)
		{
			vector<future<void>> fs;
			for (int i = 0; i < 5; i++)
				fs.push_back(pool.submitTask([]() {}));
			for (auto& f : fs)
				f.get();

			uint64_t now = pool.stats().completedTasks;
			if (now < last)
				monotonic = false;
			last = now;
		}
		wait_until([&pool]() { return pool.stats().completedTasks == 100; });
		check(monotonic, "completedTasks 单调递增，不会回退");
		check(pool.stats().completedTasks == 100, "20 轮 × 5 个任务后 completedTasks=100");
	}

	// 9. 抛异常的任务也算"完成"（异常被 packaged_task 捕获，future.get() 再抛）
	{
		ThreadPool pool;
		pool.start(1);

		future<int> f = pool.submitTask([]() -> int {
			throw runtime_error("boom");
		});
		bool threw = false;
		try
		{
			f.get();
		}
		catch (const runtime_error&)
		{
			threw = true;
		}
		check(threw, "任务里的异常通过 future.get() 重抛");

		wait_until([&pool]() { return pool.stats().completedTasks == 1; });
		check(pool.stats().completedTasks == 1, "抛异常的任务也计入 completedTasks");
	}

	return tp_test_summary("stats_test");
}
