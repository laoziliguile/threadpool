// 动态线程数（resize）的行为测试
#include <threadpool/threadpool.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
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

	// 一扇闸门：任务卡在 wait()，测试线程调 release() 放行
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
	// 1. 扩容：立刻补建线程，任务可以真的并行跑
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(2);
		check(pool.stats().totalThreads == 2, "启动 2 个线程");

		pool.resize(5);
		ThreadPoolStats s = pool.stats();
		check(s.totalThreads == 5, "resize(5) 后 totalThreads=5");
		check(s.idleThreads == 5, "新线程处于空闲状态");

		Gate gate;
		atomic<int> started{ 0 };
		vector<future<int>> fs;
		for (int i = 0; i < 5; i++)
		{
			fs.push_back(pool.submitTask([&gate, &started, i]() {
				++started;
				gate.wait();
				return i;
			}));
		}

		wait_until([&started]() { return started.load() == 5; });
		check(started.load() == 5, "5 个任务同时开跑，说明扩容后的线程真的在并行");
		check(pool.stats().runningTasks == 5, "运行中任务数为 5");

		gate.release();
		int sum = 0;
		for (auto& f : fs)
			sum += f.get();
		check(sum == 0 + 1 + 2 + 3 + 4, "5 个任务全部正常返回");
	}

	// 2. 缩容：多余的空闲线程自己退出，剩下的线程继续干活
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(6);
		check(pool.stats().totalThreads == 6, "启动 6 个线程");

		pool.resize(2);
		wait_until([&pool]() { return pool.stats().totalThreads == 2; });
		wait_until([&pool]() { return pool.stats().idleThreads == 2; });
		check(pool.stats().totalThreads == 2, "resize(2) 后线程收到 2 个");
		check(pool.stats().idleThreads == 2, "剩下 2 个线程都是空闲的");

		// 缩容后池子照常工作
		vector<future<int>> fs;
		for (int i = 0; i < 4; i++)
			fs.push_back(pool.submitTask([i]() { return i * 10; }));
		bool allOk = true;
		for (int i = 0; i < 4; i++)
			allOk = allOk && (fs[i].get() == i * 10);
		check(allOk, "缩容后提交的 4 个任务仍然全部正确完成");
	}

	// 3. 缩容不打断正在执行的任务，忙碌时线程数暂时高于目标
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(4);

		Gate gate;
		atomic<int> started{ 0 };
		vector<future<void>> fs;
		for (int i = 0; i < 4; i++)
		{
			fs.push_back(pool.submitTask([&gate, &started]() {
				++started;
				gate.wait();
			}));
		}
		wait_until([&started]() { return started.load() == 4; });
		check(started.load() == 4, "4 个任务都在执行中");

		pool.resize(2);
		this_thread::sleep_for(milliseconds(150));
		check(pool.stats().totalThreads == 4, "任务没跑完前，线程数不会因为缩容而减少");

		gate.release();
		for (auto& f : fs)
			f.get();
		wait_until([&pool]() { return pool.stats().totalThreads == 2; });
		check(pool.stats().totalThreads == 2, "任务都完成后才收敛到 2 个线程");
	}

	// 4. 缩到目标就停：不会越缩越少
	{
		ThreadPool pool;
		pool.start(5);
		pool.resize(2);
		wait_until([&pool]() { return pool.stats().totalThreads == 2; });
		this_thread::sleep_for(milliseconds(200));

		ThreadPoolStats s = pool.stats();
		check(s.totalThreads == 2, "缩容停在目标值 2，不会继续往下缩");
		check(s.idleThreads == 2, "目标达成后 2 个线程仍在待命");

		future<int> f = pool.submitTask([]() { return 42; });
		check(f.get() == 42, "缩容后仍能正常执行任务");
	}

	// 5. 连续调整：先扩、再缩、再扩
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);
		pool.resize(4);
		check(pool.stats().totalThreads == 4, "从 1 扩到 4");

		pool.resize(1);
		wait_until([&pool]() { return pool.stats().totalThreads == 1; });
		check(pool.stats().totalThreads == 1, "缩回 1 个");

		pool.resize(3);
		check(pool.stats().totalThreads == 3, "再扩到 3 个");

		vector<future<int>> fs;
		for (int i = 0; i < 3; i++)
			fs.push_back(pool.submitTask([i]() { return i + 1; }));
		check(fs[0].get() == 1 && fs[1].get() == 2 && fs[2].get() == 3, "连续调整后任务正常执行");
	}

	// 6. cached 模式：resize 改基准线程数，之后按负载继续自动增长
	{
		ThreadPool pool;
		pool.setMode(PoolMode::MODE_CACHED);
		pool.setTaskQueMaxThreshHold(64);
		pool.setThreadSizeThreshHold(8);
		pool.start(1);
		pool.resize(3);
		check(pool.stats().totalThreads == 3, "cached 模式 resize(3) 后线程数 3");

		Gate gate;
		atomic<int> started{ 0 };
		vector<future<void>> fs;
		for (int i = 0; i < 6; i++)
		{
			fs.push_back(pool.submitTask([&gate, &started]() {
				++started;
				gate.wait();
			}));
		}
		wait_until([&started]() { return started.load() == 6; });
		check(started.load() == 6, "cached 模式按负载继续增长到 6 个线程");

		gate.release();
		for (auto& f : fs)
			f.get();

		pool.resize(2);
		wait_until([&pool]() { return pool.stats().totalThreads == 2; });
		check(pool.stats().totalThreads == 2, "cached 模式也能缩到 2");
	}

	// 7. 参数与状态错误
	{
		ThreadPool pool;
		bool invalid = false;
		try
		{
			pool.resize(0);
		}
		catch (const invalid_argument&)
		{
			invalid = true;
		}
		check(invalid, "resize(0) 抛 invalid_argument");

		invalid = false;
		try
		{
			pool.resize(-3);
		}
		catch (const invalid_argument&)
		{
			invalid = true;
		}
		check(invalid, "resize(-3) 抛 invalid_argument");

		bool notRunning = false;
		try
		{
			pool.resize(2);
		}
		catch (const logic_error&)
		{
			notRunning = true;
		}
		check(notRunning, "未启动时 resize(2) 抛 logic_error");

		pool.start(2);
		pool.shutdown();
		notRunning = false;
		try
		{
			pool.resize(2);
		}
		catch (const logic_error&)
		{
			notRunning = true;
		}
		check(notRunning, "shutdown 之后 resize(2) 抛 logic_error");
	}

	return tp_test_summary("resize_test");
}
