// 生命周期接口测试：shutdown() / wait() 的语义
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
void sleepMs(int ms)
{
	this_thread::sleep_for(milliseconds(ms));
}
}

int main()
{
	// 1. wait() 一直等到"已提交的任务全部执行完"
	{
		ThreadPool pool;
		pool.start(4);

		atomic<int> done{0};
		for (int i = 0; i < 8; ++i)
		{
			pool.submitTask([&done]() { sleepMs(20); ++done; });
		}

		pool.wait();
		check(done.load() == 8, "wait: all submitted tasks finished");

		// wait() 不关闭线程池，之后还能继续提交
		check(pool.submitTask([]() { return 7; }).get() == 7, "wait: pool is still usable afterwards");
	}

	// 2. shutdown() 把队列里剩下的任务执行完，然后拒绝新任务
	{
		ThreadPool pool;
		pool.start(2);

		atomic<int> ran{0};
		vector<future<int>> results;
		for (int i = 0; i < 5; ++i)
		{
			results.push_back(pool.submitTask([&ran, i]() { sleepMs(10); ++ran; return i * i; }));
		}

		pool.shutdown();

		int sum = 0;
		for (auto& f : results)
		{
			sum += f.get();
		}
		check(sum == 0 + 1 + 4 + 9 + 16, "shutdown: queued tasks were drained");
		check(ran.load() == 5, "shutdown: every task ran exactly once");

		bool submitThrew = false;
		try
		{
			(void)pool.submitTask([]() { return 1; });
		}
		catch (const runtime_error&)
		{
			submitThrew = true;
		}
		check(submitThrew, "shutdown: submitTask throws afterwards");

		// 3. 关停后不能重新 start
		bool startThrew = false;
		try
		{
			pool.start(2);
		}
		catch (const logic_error&)
		{
			startThrew = true;
		}
		check(startThrew, "shutdown: start throws afterwards");

		// 4. shutdown() 幂等，重复调用不会挂死
		pool.shutdown();
		pool.shutdown();
	}

	// 5. 从未启动的池子：wait() / shutdown() 立即返回
	{
		ThreadPool pool;
		auto t0 = steady_clock::now();
		pool.wait();
		pool.shutdown();
		auto ms = duration_cast<milliseconds>(steady_clock::now() - t0).count();
		check(ms < 200, "not started: wait/shutdown return immediately");
	}

	// 6. 一边提交一边 shutdown：提交者要么成功、要么收到异常，不会永久卡住
	{
		ThreadPool pool;
		pool.start(2);

		atomic<bool> stop{false};
		atomic<int> accepted{0};
		atomic<int> rejected{0};
		thread producer([&]() {
			while (!stop.load())
			{
				try
				{
					pool.submitTask([]() { sleepMs(2); });
					++accepted;
				}
				catch (const runtime_error&)
				{
					++rejected;
				}
			}
		});

		sleepMs(50);
		pool.shutdown();
		stop = true;
		producer.join();

		check(accepted.load() > 0, "concurrent shutdown: tasks were accepted before shutdown");
		check(accepted.load() + rejected.load() > 0, "concurrent shutdown: producer never hung");
	}

	// 7. cached 模式：线程还在按需增长/回收时调用 shutdown，任务不能丢
	{
		ThreadPool pool;
		pool.setMode(PoolMode::MODE_CACHED);
		pool.start(1);

		atomic<int> ran{0};
		vector<future<int>> results;
		int submitted = 0;
		for (int i = 0; i < 12; ++i)
		{
			try
			{
				results.push_back(pool.submitTask([&ran]() { sleepMs(5); ++ran; return 1; }));
				++submitted;
			}
			catch (const runtime_error&)
			{
				// 队列满（1s 内没等到空位）在压测里允许出现，跳过即可
			}
		}

		pool.shutdown();

		int total = 0;
		for (auto& f : results)
		{
			total += f.get();
		}
		check(total == submitted, "cached shutdown: every accepted task ran");
		check(ran.load() == submitted, "cached shutdown: counter matches");
	}

	return tp_test_summary("LIFECYCLE API");
}
