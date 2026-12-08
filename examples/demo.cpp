// demo.cpp : 线程池示例程序
// 依次演示：提交任务并取回结果、暂停/恢复、两种关闭策略（DRAIN / DISCARD）、动态调整线程数、自动调节。
//

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <thread>
#include <vector>

#include <threadpool/threadpool.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// 必须放在 <windows.h> 之后：C++17 引入了 std::byte，而 windows.h 里的 rpcndr.h
// 声明了全局的 typedef unsigned char byte。using namespace std; 若写在它前面，
// 编译器看到 byte 就会报 "reference to 'byte' is ambiguous"。
using namespace std;
using namespace std::chrono;

namespace
{
	// 等待某个条件成立，最多等 timeout_ms，避免示例里写死 sleep 造成时序不稳
	template <typename Pred>
	void wait_until(Pred pred, int timeout_ms = 5000)
	{
		auto deadline = steady_clock::now() + milliseconds(timeout_ms);
		while (!pred() && steady_clock::now() < deadline)
			this_thread::sleep_for(milliseconds(1));
	}

	void section(const char* title)
	{
		cout << "\n== " << title << " ==" << endl;
	}
}

int main()
{
#ifdef _WIN32
	// 源码统一为 UTF-8，编译出的字符串字面量也是 UTF-8 字节；
	// 把控制台代码页也设为 UTF-8，否则中文输出会显示成乱码。
	SetConsoleOutputCP(CP_UTF8);
	SetConsoleCP(CP_UTF8);
#endif

	// 1. 提交任务并取回结果 -------------------------------------------------
	section("1. 提交任务并取回结果");
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64); // 示例默认上限是 2，这里调大免得演示被"队列满"打断
		pool.start(2);

		// submitTask 是可变参模板：可调用对象和实参分开传，返回 std::future<R>
		future<int> add = pool.submitTask([](int a, int b) { return a + b; }, 1, 2);
		future<int> sum = pool.submitTask([](int b, int e) {
			int s = 0;
			for (int i = b; i <= e; i++)
				s += i;
			return s;
			}, 1, 100);

		cout << "1 + 2 = " << add.get() << endl;
		cout << "1 + ... + 100 = " << sum.get() << endl;

		pool.wait(); // 析构也会等，这里显式写出来说明语义

		ThreadPoolStats s = pool.stats();
		cout << "stats: 线程 " << s.totalThreads << "，空闲 " << s.idleThreads
			<< "，队列 " << s.queuedTasks << "，运行中 " << s.runningTasks
			<< "，完成 " << s.completedTasks << endl;
	}

	// 2. 暂停 / 恢复 --------------------------------------------------------
	section("2. 暂停 / 恢复");
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(2);

		atomic<int> done{ 0 };
		pool.pause();
		future<int> f = pool.submitTask([&done]() { ++done; return 7; });

		this_thread::sleep_for(milliseconds(200));
		bool ready = f.wait_for(milliseconds(0)) == future_status::ready;
		cout << "暂停中：done=" << done.load()
			<< "，future " << (ready ? "已就绪" : "未就绪（任务还没被取走）") << endl;

		pool.resume();
		cout << "resume 后：future=" << f.get() << "，done=" << done.load() << endl;

		pool.wait();
	}

	// 3. 关闭策略 DRAIN：先把队列里的任务跑完 ---------------------------------
	section("3. 关闭策略 DRAIN：先把队列里的任务跑完");
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);

		atomic<int> done{ 0 };
		for (int i = 0; i < 5; i++)
		{
			pool.submitTask([&done]() {
				this_thread::sleep_for(milliseconds(10));
				++done;
			});
		}

		pool.shutdown(); // 默认就是 ShutdownPolicy::DRAIN
		cout << "shutdown() 返回后 done=" << done.load() << "（队列里的 5 个任务全部执行完）" << endl;
	}

	// 4. 关闭策略 DISCARD：丢弃还没开始的任务 ---------------------------------
	section("4. 关闭策略 DISCARD：丢弃还没开始的任务");
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(1);

		atomic<int> started{ 0 };
		atomic<int> finished{ 0 };

		// 先占住唯一的 worker，让后面的任务只能排队
		pool.submitTask([&started, &finished]() {
			++started;
			this_thread::sleep_for(milliseconds(200));
			++finished;
		});
		wait_until([&started]() { return started.load() == 1; });

		vector<future<int>> queued;
		for (int i = 0; i < 3; i++)
			queued.push_back(pool.submitTask([]() { return 42; }));

		pool.shutdown(ShutdownPolicy::DISCARD);
		cout << "DISCARD 返回时：运行中的任务 finished=" << finished.load() << "（仍然跑完）" << endl;

		int dropped = 0;
		for (auto& f : queued)
		{
			try
			{
				f.get();
			}
			catch (const future_error& e)
			{
				if (e.code() == future_errc::broken_promise)
					++dropped;
			}
		}
		cout << "排队中的 3 个任务：" << dropped << " 个被丢弃，get() 抛 broken_promise" << endl;
	}

	// 5. 动态调整线程数 ---------------------------------------------------
	section("5. 动态调整线程数");
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.start(2);
		cout << "启动后线程数：" << pool.stats().totalThreads << endl;

		pool.resize(5);
		cout << "resize(5) 后线程数：" << pool.stats().totalThreads << endl;

		pool.resize(2);
		wait_until([&pool]() { return pool.stats().totalThreads == 2; });
		cout << "resize(2) 后线程数：" << pool.stats().totalThreads << "（多余的线程空闲退出）" << endl;
	}

	// 6. 自动调节线程数（不用自己传 n）-------------------------------------
	section("6. 自动调节线程数");
	{
		ThreadPool pool;
		pool.setTaskQueMaxThreshHold(64);
		pool.setThreadSizeThreshHold(8); // 自动调节的线程数上限
		pool.setAutoTune(true); // 打开后线程数由池内策略自己决定
		pool.start(1);
		cout << "start(1) 后线程数：" << pool.stats().totalThreads << endl;

		vector<future<int>> fs;
		for (int i = 0; i < 6; i++)
		{
			fs.push_back(pool.submitTask([](int x) {
				this_thread::sleep_for(milliseconds(100));
				return x * x;
			}, i));
		}
		cout << "提交 6 个任务后线程数：" << pool.stats().totalThreads << endl;

		int sum = 0;
		for (auto& f : fs)
			sum += f.get();
		cout << "结果和：" << sum << "，等空闲后线程数会自己缩回来" << endl;

		wait_until([&pool]() { return pool.stats().totalThreads == 1; });
		cout << "空闲后线程数：" << pool.stats().totalThreads << endl;
	}

	cout << "\ndemo ok" << endl;
	return 0;
}
