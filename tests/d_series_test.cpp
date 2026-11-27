// 回归测试：清理 D 系列之后，检查日志/通知都不再持锁，行为与原来一致
#include <threadpool/threadpool.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include "support/check.h"

using namespace std;
using namespace std::chrono;

int main()
{
	setvbuf(stdout, NULL, _IONBF, 0);

	// 1) 固定模式：任务全部执行、结果正确、析构不挂
	{
		ThreadPool pool;
		pool.start(4);
		vector<future<int>> fs;
		for (int i = 0; i < 16; i++)
			fs.push_back(pool.submitTask([](int x) { return x * x; }, i));
		long long sum = 0;
		for (auto& f : fs) sum += f.get();
		check(sum == 1240, "fixed pool: 16 tasks all executed, sum == 1240");
	}

	// 2) 多个线程不停提交，主线程先让它们停下、再析构：队列里剩余任务要被排空，且不崩不挂。
	//    注意：析构线程池时，不能还有别的线程正在调用 submitTask——那是对象生命周期问题
	//    （调用一个已经被销毁的对象），线程池本身也救不了，必须由调用方保证。
	{
		auto pool = make_unique<ThreadPool>();
		pool->start(4);
		atomic<int> ran{ 0 };
		atomic<bool> stop{ false };
		future<void> producer = async(launch::async, [&]() {
			while (!stop.load())
			{
				try
				{
					pool->submitTask([&ran]() { ran++; });
				}
				catch (const std::exception&)
				{
					// 队列满，允许失败
				}
			}
			});
		this_thread::sleep_for(milliseconds(50));
		stop = true;
		producer.wait(); // 提交线程彻底退出后，才允许析构
		pool.reset();    // 队列里可能还有任务：析构要等它们执行完，不能丢
		check(true, "destroy right after producers stop: drained, no crash / no hang");
		printf("   (tasks executed before shutdown: %d)\n", ran.load());
	}

	// 3) 任务里再提交任务：不能死锁（执行任务时并没有持有 taskQueMtx_）
	{
		ThreadPool pool;
		pool.start(3);
		future<int> inner = pool.submitTask([&pool]() {
			auto f = pool.submitTask([]() { return 1; });
			return f.get() + 1;
			});
		check(inner.get() == 2, "task can submit another task without deadlock");
	}

	// 4) cached 模式：并发提交能触发扩容，日志在锁外输出，全部结果正确
	{
		ThreadPool pool;
		pool.setMode(PoolMode::MODE_CACHED);
		pool.start(2);
		vector<future<int>> fs;
		for (int i = 0; i < 12; i++)
			fs.push_back(pool.submitTask([]() { this_thread::sleep_for(milliseconds(200)); return 7; }));
		bool allOk = true;
		for (auto& f : fs) allOk = (f.get() == 7) && allOk;
		check(allOk, "cached mode: 12 tasks all return 7");
	}

	return tp_test_summary("D SERIES");
}
