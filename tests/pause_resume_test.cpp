// 暂停 / 恢复（pause / resume）的行为测试
#include <threadpool/threadpool.h>

#include <atomic>
#include <chrono>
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
}

int main()
{
	// 1. 暂停后提交的任务不会执行，resume 之后才执行
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64); // 默认队列上限只有 2，这些用例会提交更多任务
		pool.start(2);
		pool.pause();
		check(pool.isPaused(), "pause() 之后 isPaused() 为 true");

		atomic<int> done{ 0 };
		future<int> r = pool.submitTask([&done]() -> int { ++done; return 7; });

		this_thread::sleep_for(milliseconds(200));
		check(done.load() == 0, "暂停期间提交的任务不会被执行");
		check(r.wait_for(milliseconds(0)) == future_status::timeout, "暂停期间任务的 future 不会就绪");

		pool.resume();
		check(!pool.isPaused(), "resume() 之后 isPaused() 为 false");
		check(r.get() == 7, "resume() 之后任务执行并返回结果");
		pool.wait();
	}

	// 2. 暂停不打断正在执行的任务，只挡住新任务
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64); // 默认队列上限只有 2，这些用例会提交更多任务
		pool.start(2);

		atomic<int> started{ 0 };
		atomic<int> finished{ 0 };
		for (int i = 0; i < 2; i++)
		{
			pool.submitTask([&started, &finished]() {
				++started;
				this_thread::sleep_for(milliseconds(200));
				++finished;
			});
		}
		wait_until([&started]() { return started.load() == 2; });
		check(started.load() == 2, "两个任务都已经开始执行");

		pool.pause();
		this_thread::sleep_for(milliseconds(400));
		check(finished.load() == 2, "暂停不会打断正在执行的任务，它们会跑完");

		for (int i = 0; i < 3; i++)
			pool.submitTask([&finished]() { ++finished; });
		this_thread::sleep_for(milliseconds(200));
		check(finished.load() == 2, "暂停期间新提交的任务不会被取走");

		pool.resume();
		pool.wait();
		check(finished.load() == 5, "resume() 之后暂停期间提交的任务全部执行");
	}

	// 3. 重复 pause / resume 是幂等的
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64); // 默认队列上限只有 2，这些用例会提交更多任务
		pool.start(1);
		pool.pause();
		pool.pause();
		pool.resume();
		pool.resume();
		check(!pool.isPaused(), "重复 pause / resume 之后状态正确");

		future<int> r = pool.submitTask([]() { return 42; });
		check(r.get() == 42, "幂等恢复之后仍能正常提交任务");
		pool.wait();
	}

	// 4. 未启动 / 已 shutdown 时的错误语义
	{
		ThreadPool pool;
		bool thrown = false;
		try { pool.pause(); } catch (const logic_error&) { thrown = true; }
		check(thrown, "线程池未启动时 pause() 抛 std::logic_error");

		pool.setTaskQueMaxThreshHold(64); // 默认队列上限只有 2，这些用例会提交更多任务
		pool.start(1);
		pool.shutdown();

		thrown = false;
		try { pool.pause(); } catch (const logic_error&) { thrown = true; }
		check(thrown, "shutdown() 之后 pause() 抛 std::logic_error");

		pool.resume(); // 空操作，不抛
		check(!pool.isPaused(), "shutdown() 之后 resume() 是空操作");
	}

	// 5. 暂停中 shutdown：先把队列里的任务跑完，不丢任务
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64); // 默认队列上限只有 2，这些用例会提交更多任务
		pool.start(2);
		pool.pause();

		atomic<int> done{ 0 };
		vector<future<int>> futures;
		for (int i = 0; i < 5; i++)
			futures.push_back(pool.submitTask([&done]() { return ++done; }));

		pool.shutdown();
		check(done.load() == 5, "暂停中 shutdown() 会把队列里剩下的任务执行完");

		int sum = 0;
		for (auto& f : futures)
			sum += f.get();
		check(sum == 15, "shutdown 排空队列后所有 future 都有结果");
	}

	// 6. 暂停期间 wait() 会一直等
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64); // 默认队列上限只有 2，这些用例会提交更多任务
		pool.start(1);
		pool.pause();

		atomic<int> done{ 0 };
		pool.submitTask([&done]() { ++done; });

		atomic<bool> wait_returned{ false };
		thread waiter([&pool, &wait_returned]() {
			pool.wait();
			wait_returned = true;
		});

		this_thread::sleep_for(milliseconds(200));
		check(!wait_returned.load(), "暂停期间 wait() 不会提前返回");

		pool.resume();
		waiter.join();
		check(wait_returned.load(), "resume() 之后 wait() 返回");
		check(done.load() == 1, "wait() 返回时任务已经执行完");
	}

	// 7. cached 模式下暂停同样生效
	{
		ThreadPool pool;
		pool.setMode(PoolMode::MODE_CACHED);
		pool.setTaskQueMaxThreshHold(64); // 默认队列上限只有 2，这些用例会提交更多任务
		pool.start(1);
		pool.pause();

		atomic<int> done{ 0 };
		for (int i = 0; i < 3; i++)
			pool.submitTask([&done]() { ++done; });

		this_thread::sleep_for(milliseconds(150));
		check(done.load() == 0, "cached 模式下暂停同样不会取任务");

		pool.resume();
		pool.wait();
		check(done.load() == 3, "cached 模式恢复后任务全部执行");
	}

	// 8. 暂停期间提交的任务保持先进先出
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64); // 默认队列上限只有 2，这些用例会提交更多任务
		pool.start(1);
		pool.pause();

		mutex mtx;
		vector<int> order;
		for (int i = 0; i < 4; i++)
		{
			pool.submitTask([&mtx, &order, i]() {
				lock_guard<mutex> lock(mtx);
				order.push_back(i);
			});
		}

		pool.resume();
		pool.wait();
		check(order == vector<int>({ 0, 1, 2, 3 }), "暂停期间提交的任务按提交顺序执行");
	}

	return tp_test_summary("PAUSE RESUME");
}
