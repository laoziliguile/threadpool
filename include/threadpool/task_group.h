#ifndef THREADPOOL_TASK_GROUP_H
#define THREADPOOL_TASK_GROUP_H

#include <cstddef>
#include <exception>
#include <future>
#include <mutex>
#include <vector>

#include "thread_pool.h"

// 任务组：把一组任务绑成"一次 join 的单元"，用来做结构化并发。
// 典型用法：
//     TaskGroup group(pool);
//     for (int i = 0; i < n; ++i)
//         group.submit(work, i);
//     group.wait();          // 等全部完成；任务里的异常在这里重抛
// 也可以只靠析构等待（出作用域即 join），但析构不能抛异常，
// 所以需要观察任务异常时必须显式调用 wait()。
// 注意：wait() 不能在任务函数内部调用（会等待自己所在的线程，可能自等待死锁）。
class TaskGroup
{
public:
	explicit TaskGroup(ThreadPool& pool)
		: pool_(pool)
	{
	}

	// 析构时等全部任务结束：这样"出作用域"就等于 join，不会留下没人等的任务。
	// 异常在 wait() 里已经记录，这里吞掉——析构函数抛异常会直接 terminate。
	~TaskGroup()
	{
		try
		{
			wait();
		}
		catch (...)
		{
		}
	}

	TaskGroup(const TaskGroup&) = delete;
	TaskGroup& operator=(const TaskGroup&) = delete;

	// 提交一个任务。任务的返回值会被丢弃（任务组只关心"全部完成"和异常）。
	// 实参按值保存进任务，值类别（左值/右值）在提交点就已确定，执行时原样转发。
	template <typename Func, typename... Args>
	void submit(Func&& func, Args&&... args)
	{
		// 复用 TaskBinder：它用 tuple 保存 decay 后的实参，再按 std::forward<Args>
		// 展开，右值参数不会像 std::bind 那样一律变成左值。
		TaskBinder<Func, Args...> binder(std::forward<Func>(func), std::forward<Args>(args)...);

		// 任务组只存 future<void>：包一层把返回值丢掉，
		// 这样返回类型各不相同的任务也能放进同一个 vector。
		std::future<void> future = pool_.submitTask(
			[binder = std::move(binder)]() mutable {
				binder();
			});

		// submitTask 成功后才记录 future；提交失败（队列满/池子已停止）会抛异常，
		// 此时什么都不用记，异常直接抛给调用方。
		std::lock_guard<std::mutex> lock(mtx_);
		pending_.push_back(std::move(future));
	}

	// 等待当前已经提交的全部任务结束；有任务抛异常时，等其余任务结束后重抛第一个。
	// 返回后可以继续 submit，任务组可以重复使用。
	void wait()
	{
		std::vector<std::future<void>> pending;
		{
			std::lock_guard<std::mutex> lock(mtx_);
			pending.swap(pending_);
		}

		std::exception_ptr firstError;
		for (auto& f : pending)
		{
			try
			{
				f.get();
			}
			catch (...)
			{
				if (!firstError)
					firstError = std::current_exception();
			}
		}

		if (firstError)
			std::rethrow_exception(firstError);
	}

	// 还没被 wait() 收走的任务数（已执行完但没 wait 的也算在内）。
	std::size_t size() const
	{
		std::lock_guard<std::mutex> lock(mtx_);
		return pending_.size();
	}

private:
	ThreadPool& pool_; // 任务组不拥有线程池，生命周期由调用方保证
	mutable std::mutex mtx_; // 保护 pending_：允许从多个线程同时 submit / wait
	std::vector<std::future<void>> pending_; // 已提交、还没被 wait() 收走的任务
};

#endif
