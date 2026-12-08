// 自动调节（setAutoTune）的行为测试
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
	// 1. 默认关闭：线程数保持不变
	{
		ThreadPool pool;
		pool.start(2);
		check(!pool.isAutoTune(), "默认没有开启自动调节");
		check(!pool.stats().autoTune, "stats 里 autoTune=false");

		this_thread::sleep_for(milliseconds(800));
		check(pool.stats().totalThreads == 2, "未开启自动调节时，空闲再久线程数也不变");
	}

	// 2. 自动扩容：任务比线程多时自己补线程；任务做完后自己缩回来
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.setThreadSizeThreshHold(8); // 自动调节的线程数上限
		pool.setAutoTune(true);
		pool.start(1);
		check(pool.stats().totalThreads == 1, "start(1) 初始 1 个线程");
		check(pool.isAutoTune(), "自动调节已开启");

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
		check(started.load() == 6, "6 个任务同时开跑：线程池自己补到了 6 个线程");
		check(pool.stats().totalThreads == 6, "线程数自动涨到 6");

		gate.release();
		for (auto& f : fs)
			f.get();

		// 3. 自动缩容
		wait_until([&pool]() { return pool.stats().totalThreads == 1; }, 8000);
		check(pool.stats().totalThreads == 1, "任务做完、空闲后线程数自动缩回 1");

		this_thread::sleep_for(milliseconds(500));
		check(pool.stats().totalThreads == 1, "缩到下限 1 后不再继续缩");

		future<int> f = pool.submitTask([]() { return 42; });
		check(f.get() == 42, "自动缩容后仍能正常执行任务");
	}

	// 4. 自动扩容受线程数上限约束
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.setThreadSizeThreshHold(3);
		pool.setAutoTune(true);
		pool.start(1);

		Gate gate;
		atomic<int> started{ 0 };
		vector<future<int>> fs;
		for (int i = 0; i < 6; i++)
		{
			fs.push_back(pool.submitTask([&gate, &started, i]() {
				++started;
				gate.wait();
				return i;
			}));
		}

		wait_until([&started]() { return started.load() == 3; });
		this_thread::sleep_for(milliseconds(300));
		check(pool.stats().totalThreads == 3, "线程数被上限卡在 3，不会无限扩");
		check(started.load() == 3, "同时只有 3 个任务在跑，其余排队");

		gate.release();
		int sum = 0;
		for (auto& f : fs)
			sum += f.get();
		check(sum == 0 + 1 + 2 + 3 + 4 + 5, "6 个任务最终全部完成（多出来的排队执行）");
	}

	// 5. 运行中开关：打开后开始缩容，关闭后停止调节
	{
		ThreadPool pool;
		pool.start(2);
		this_thread::sleep_for(milliseconds(800));
		check(pool.stats().totalThreads == 2, "开关打开前线程数保持 2");

		pool.setAutoTune(true);
		check(pool.isAutoTune(), "运行中打开自动调节");
		wait_until([&pool]() { return pool.stats().totalThreads == 1; }, 8000);
		check(pool.stats().totalThreads == 1, "打开后空闲线程被回收，缩到 1");

		pool.setAutoTune(false);
		check(!pool.isAutoTune(), "运行中关闭自动调节");
		this_thread::sleep_for(milliseconds(600));
		check(pool.stats().totalThreads == 1, "关闭后不再自动缩容");

		vector<future<int>> fs;
		for (int i = 0; i < 3; i++)
			fs.push_back(pool.submitTask([i]() { return i + 1; }));
		check(fs[0].get() == 1 && fs[1].get() == 2 && fs[2].get() == 3, "关闭自动调节后仍能正常执行任务");
	}

	// 6. 暂停期间不缩容，恢复后才缩
	{
		ThreadPool pool;
		pool.setAutoTune(true);
		pool.start(3);

		pool.pause();
		this_thread::sleep_for(milliseconds(1200));
		check(pool.stats().totalThreads == 3, "暂停期间不缩容");

		pool.resume();
		wait_until([&pool]() { return pool.stats().totalThreads == 1; }, 8000);
		check(pool.stats().totalThreads == 1, "恢复后空闲线程才被回收");
	}

	// 7. 自动调节与 resize 互斥
	{
		ThreadPool pool;
		pool.setAutoTune(true);
		pool.start(2);

		bool logicErr = false;
		try
		{
			pool.resize(3);
		}
		catch (const logic_error&)
		{
			logicErr = true;
		}
		check(logicErr, "自动调节开启时 resize 抛 logic_error");

		pool.setAutoTune(false);
		pool.resize(3);
		check(pool.stats().totalThreads == 3, "关闭自动调节后 resize 恢复可用");
	}

	// 8. 扩容后的统计一致
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.setThreadSizeThreshHold(4);
		pool.setAutoTune(true);
		pool.start(1);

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

		ThreadPoolStats s = pool.stats();
		check(s.totalThreads == 4 && s.runningTasks == 4 && s.queuedTasks == 0,
			"扩容后统计一致：4 个线程、4 个任务在跑、队列为空");

		gate.release();
		for (auto& f : fs)
			f.get();
	}

	return tp_test_summary("auto_tune_test");
}
