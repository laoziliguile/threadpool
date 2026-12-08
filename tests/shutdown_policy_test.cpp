// 关闭策略（ShutdownPolicy）的行为测试
#include <threadpool/threadpool.h>

#include <atomic>
#include <chrono>
#include <future>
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

	// 判断 future.get() 是否以 broken_promise 结束
	template <typename F>
	bool is_broken_promise(F& f)
	{
		try
		{
			f.get();
		}
		catch (const future_error& e)
		{
			return e.code() == future_errc::broken_promise;
		}
		catch (...)
		{
			return false;
		}
		return false;
	}
}

int main()
{
	// 1. 默认策略是 DRAIN：队列里的任务全部执行完
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);

		atomic<int> done{ 0 };
		for (int i = 0; i < 5; i++)
			pool.submitTask([&done]() { ++done; });

		pool.shutdown();
		check(done.load() == 5, "默认 shutdown() 是 DRAIN，队列里 5 个任务全部执行");
	}

	// 2. DISCARD：丢弃还没开始的任务，对应 future 以 broken_promise 结束
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);

		atomic<int> started{ 0 };
		future<void> running = pool.submitTask([&started]() {
			++started;
			this_thread::sleep_for(milliseconds(300));
		});
		wait_until([&started]() { return started.load() == 1; });
		check(started.load() == 1, "第一个任务已经开始执行");

		vector<future<int>> queued;
		for (int i = 0; i < 4; i++)
			queued.push_back(pool.submitTask([]() { return 42; }));

		pool.shutdown(ShutdownPolicy::DISCARD);
		running.get(); // 正在执行的任务不受影响

		int broken = 0;
		for (auto& f : queued)
			if (is_broken_promise(f))
				++broken;
		check(broken == 4, "DISCARD 后 4 个排队任务的 future 都是 broken_promise");
	}

	// 3. DISCARD 仍然等正在执行的任务跑完
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);

		atomic<int> started{ 0 };
		atomic<int> finished{ 0 };
		pool.submitTask([&started, &finished]() {
			++started;
			this_thread::sleep_for(milliseconds(300));
			++finished;
		});
		wait_until([&started]() { return started.load() == 1; });

		auto begin = steady_clock::now();
		pool.shutdown(ShutdownPolicy::DISCARD);
		auto elapsed = duration_cast<milliseconds>(steady_clock::now() - begin).count();

		check(finished.load() == 1, "shutdown(DISCARD) 返回时运行中的任务已经跑完");
		check(elapsed >= 150, "shutdown(DISCARD) 确实等待了运行中的任务");
	}

	// 4. 重复调用、以及关停后切换策略都是幂等的
	{
		ThreadPool pool;
		pool.start(1);
		pool.shutdown(ShutdownPolicy::DISCARD);

		auto begin = steady_clock::now();
		pool.shutdown(); // 已关停：立即返回，不会再执行任何策略
		auto elapsed = duration_cast<milliseconds>(steady_clock::now() - begin).count();
		check(elapsed < 1000, "重复 shutdown 不会挂起");

		bool thrown = false;
		try { pool.submitTask([]() { return 1; }); }
		catch (const runtime_error&) { thrown = true; }
		check(thrown, "关停后提交任务抛 runtime_error");
	}

	// 5. 卡在"队列满"上的提交者，会在关停时收到异常而不是把任务塞进死池
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(1);
		pool.start(1);

		atomic<int> started{ 0 };
		pool.submitTask([&started]() {
			++started;
			this_thread::sleep_for(milliseconds(300));
		});
		wait_until([&started]() { return started.load() == 1; });

		pool.submitTask([]() {}); // 占满唯一的队列位置

		atomic<bool> rejected{ false };
		thread submitter([&pool, &rejected]() {
			try
			{
				pool.submitTask([]() {});
			}
			catch (const runtime_error&)
			{
				rejected = true;
			}
		});

		this_thread::sleep_for(milliseconds(100)); // 让它卡在 wait_for 上
		pool.shutdown(ShutdownPolicy::DISCARD);
		submitter.join();
		check(rejected.load(), "关停时卡在队列满上的提交者抛异常，而不是把任务塞进死池");
	}

	// 6. 暂停中用 DISCARD：队列里的任务被丢弃，future 抛 broken_promise
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(2);
		pool.pause();

		vector<future<int>> futures;
		for (int i = 0; i < 3; i++)
			futures.push_back(pool.submitTask([]() { return 1; }));

		this_thread::sleep_for(milliseconds(100));
		pool.shutdown(ShutdownPolicy::DISCARD);

		int broken = 0;
		for (auto& f : futures)
			if (is_broken_promise(f))
				++broken;
		check(broken == 3, "暂停中 DISCARD 丢弃队列任务，future 都是 broken_promise");
	}

	// 7. 析构等价于 DRAIN：不显式 shutdown 也不丢任务
	{
		atomic<int> done{ 0 };
		{
			ThreadPool pool;
			pool.setTaskQueMaxThreshHold(64);
			pool.start(2);
			for (int i = 0; i < 4; i++)
				pool.submitTask([&done]() { ++done; });
		}
		check(done.load() == 4, "析构函数默认按 DRAIN 执行完队列里的任务");
	}

	// 8. 显式 DRAIN 与默认参数等价
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);
		atomic<int> done{ 0 };
		for (int i = 0; i < 3; i++)
			pool.submitTask([&done]() { ++done; });
		pool.shutdown(ShutdownPolicy::DRAIN);
		check(done.load() == 3, "shutdown(ShutdownPolicy::DRAIN) 与默认行为一致");
	}

	return tp_test_summary("SHUTDOWN POLICY");
}
