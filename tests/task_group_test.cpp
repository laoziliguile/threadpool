// TaskGroup（任务组）的行为测试
#include <threadpool/threadpool.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "support/check.h"

using namespace std;
using namespace std::chrono;

namespace
{
	struct Recorder
	{
		int total = 0;

		void add(int v)
		{
			total += v;
		}
	};

	int& reference_result(int& target)
	{
		return target;
	}
}

int main()
{
	// 1. 基本用法：全部任务执行一次，wait() 阻塞到全部完成
	{
		ThreadPool pool;
		pool.start(4);

		atomic<int> count{ 0 };
		atomic<int> sum{ 0 };

		TaskGroup group(pool);
		for (int i = 1; i <= 100; ++i)
		{
			group.submit([&count, &sum, i]() {
				sum += i;
				count++;
				});
		}

		check(group.size() == 100, "task group: size() counts submitted tasks");
		group.wait();
		check(count.load() == 100, "task group: every task ran exactly once");
		check(sum.load() == 5050, "task group: task bodies produced the right result");
		check(group.size() == 0, "task group: wait() drains the pending list");
	}

	// 2. 返回值被丢弃；返回引用、成员函数指针也都能提交（复用 TaskBinder 的能力）
	{
		ThreadPool pool;
		pool.start(2);

		Recorder recorder;
		int value = 0;

		TaskGroup group(pool);
		group.submit([]() { return string("discarded"); });          // 非 void 返回值
		group.submit(reference_result, std::ref(value));             // 返回 int&
		group.submit(&Recorder::add, &recorder, 7);                  // 成员函数指针
		group.wait();

		check(recorder.total == 7, "task group: member function pointer works");
		check(value == 0, "task group: reference result is discarded without touching the object");
	}

	// 3. 任务抛异常：wait() 重抛第一个异常，其余任务仍然执行完
	{
		ThreadPool pool;
		pool.start(2);

		atomic<int> ran{ 0 };
		TaskGroup group(pool);
		group.submit([&ran]() { ran++; });
		group.submit([]() { throw runtime_error("boom"); });
		group.submit([&ran]() { ran++; });

		bool caught = false;
		string message;
		try
		{
			group.wait();
		}
		catch (const exception& e)
		{
			caught = true;
			message = e.what();
		}

		check(caught && message == "boom", "task group: wait() rethrows the task exception");
		check(ran.load() == 2, "task group: other tasks still ran after one threw");
	}

	// 4. 析构等待：TaskGroup 出作用域时等价于 join
	{
		ThreadPool pool;
		pool.start(1);

		atomic<bool> done{ false };
		{
			TaskGroup group(pool);
			group.submit([&done]() {
				this_thread::sleep_for(milliseconds(100));
				done = true;
				});
		}
		check(done.load(), "task group: destructor waits for submitted tasks");
	}

	// 5. 空组、复用：空 wait() 立即返回；wait() 之后还能继续提交
	{
		ThreadPool pool;
		pool.start(2);

		atomic<int> n{ 0 };
		TaskGroup group(pool);
		group.wait();                       // 空组直接返回
		group.submit([&n]() { n++; });
		group.wait();
		group.submit([&n]() { n++; });
		group.wait();

		check(n.load() == 2, "task group: empty wait() returns and the group is reusable");
	}

	// 6. 多线程同时提交：submit() 对任务组内部状态是线程安全的
	{
		ThreadPool pool;
		pool.start(4);

		atomic<int> n{ 0 };
		TaskGroup group(pool);

		vector<thread> submitters;
		for (int t = 0; t < 4; ++t)
		{
			submitters.emplace_back([&group, &n]() {
				for (int i = 0; i < 25; ++i)
					group.submit([&n]() { n++; });
				});
		}
		for (auto& th : submitters)
			th.join();

		group.wait();
		check(n.load() == 100, "task group: concurrent submit() is safe");
	}

	// 7. 池子关停后提交：异常透传，失败的任务不会被记录进任务组
	{
		ThreadPool pool;
		pool.start(1);

		TaskGroup group(pool);
		group.submit([]() {});
		group.wait();
		pool.shutdown();

		bool caught = false;
		string message;
		try
		{
			group.submit([]() {});
		}
		catch (const exception& e)
		{
			caught = true;
			message = e.what();
		}

		check(caught && message == "submitTask: thread pool is not running",
			"task group: submit() after shutdown() throws");
		check(group.size() == 0, "task group: a failed submit is not recorded");
	}

	// 8. 只能等待，不能拷贝：避免两个任务组共享一份待等列表
	static_assert(!is_copy_constructible<TaskGroup>::value,
		"TaskGroup must not be copyable");

	return tp_test_summary("TASK GROUP");
}
