#ifndef THREADPOOL_THREAD_POOL_H
#define THREADPOOL_THREAD_POOL_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "detail/config.h"
#include "detail/task_binder.h"
#include "detail/thread.h"

// 线程池支持的模式
enum class PoolMode
{
	MODE_FIXED,  // 固定数量的线程
	MODE_CACHED, // 线程数量可动态增长
};

// 关闭策略
enum class ShutdownPolicy
{
	DRAIN,   // 排空：先把队列里剩下的任务执行完，再回收线程（默认，析构用的就是它）
	DISCARD, // 丢弃：队列里还没开始的任务直接丢掉，正在执行的任务仍然跑完
};

// 线程池运行状态快照。
// 由 stats() 在 taskQueMtx_ 锁内一次性读出，字段之间相互一致；
// 拿到的是"那一刻"的副本，之后线程池继续运行不会影响它。
struct ThreadPoolStats
{
	std::size_t queuedTasks;      // 队列里等待执行的任务数
	std::size_t runningTasks;     // 正在被工作线程执行的任务数
	std::size_t idleThreads;      // 空闲等待任务的线程数
	std::size_t totalThreads;     // 当前工作线程总数
	std::uint64_t completedTasks; // 从启动以来执行完成的任务总数（只增不减，shutdown 后仍保留）
	bool isRunning;               // 是否已启动且还没 shutdown
	bool isPaused;                // 是否处于暂停状态
	bool autoTune;                // 是否启用内部自动调节
};

// 线程池类型
class ThreadPool
{
public:
	// 线程池构造
	ThreadPool()
		: initThreadSize_(0)
		, threadSizeThreshHold_(THREAD_MAX_THRESHHOLD)
		, curThreadSize_(0)
		, idleThreadSize_(0)
		, taskSize_(0)
		, runningTaskSize_(0)
		, completedTaskSize_(0)
		, taskQueMaxThreshHold_(TASK_MAX_THRESHHOLD)
		, poolMode_(PoolMode::MODE_FIXED)
		, isPoolRunning_(false)
		, shutdownDone_(false)
		, isPaused_(false)
		, shrinkTarget_(0)
		, autoTune_(false)
		, autoTuneLastActive_(std::chrono::steady_clock::now())
		, autoTuneLastShrink_(std::chrono::steady_clock::now())
	{}

	// 线程池析构：等价于 shutdown()，把队列里剩下的任务执行完再回收所有工作线程。
	// 关停的顺序和原因见 shutdown() 的注释。
	~ThreadPool()
	{
		shutdown();
	}

	// 设置线程池的工作模式
	// 启动之后再改会静默失效：线程数量和增长策略已经按旧模式跑起来了。
	// 悄悄忽略调用方的请求比直接报错更难查，所以启动后拒绝修改。
	void setMode(PoolMode mode)
	{
		if (checkRunningState())
			throw std::logic_error("setMode: the pool has already started");
		poolMode_ = mode;
	}

	// 设置task任务队列上线阈值
	void setTaskQueMaxThreshHold(int threshhold)
	{
		if (checkRunningState())
			throw std::logic_error("setTaskQueMaxThreshHold: the pool has already started");
		taskQueMaxThreshHold_ = threshhold;
	}

	// 设置线程数上限：cached 模式按负载自动扩时用它，自动调节（setAutoTune）也用它。
	// 固定模式下设置它没有副作用，之后打开自动调节就直接生效。
	void setThreadSizeThreshHold(int threshhold)
	{
		if (checkRunningState())
			throw std::logic_error("setThreadSizeThreshHold: the pool has already started");
		threadSizeThreshHold_ = threshhold;
	}

	// 给线程池提交任务
	// 使用可变参模板编程，让submitTask可以接收任意任务函数和任意数量的参数
	// pool.submitTask(sum1, 10, 20);   csdn  大秦坑王  右值引用+引用折叠原理
	// 返回值future<>
	template<typename Func, typename... Args>
	auto submitTask(Func&& func, Args&&... args) -> std::future<TaskResult<Func, Args...>>
	{
		// 打包任务，放入任务队列里面
		using RType = TaskResult<Func, Args...>;
		auto task = std::make_shared<std::packaged_task<RType()>>(
			TaskBinder<Func, Args...>(std::forward<Func>(func), std::forward<Args>(args)...));
		std::future<RType> result = task->get_future();

		// 获取锁
		std::unique_lock<std::mutex> lock(taskQueMtx_);

		// 没启动或已经关停：任务塞进去也没人执行（future 永远不 ready），
		// 而且析构可能已经认为"线程都退出了"。必须在锁内判断——析构是在同一把锁里
		// 置 isPoolRunning_ = false 的，这里看到 false 就说明它正在回收资源。
		if (!isPoolRunning_)
			throw std::runtime_error("submitTask: thread pool is not running");

		// 用户提交任务，最长不能阻塞超过1s，否则判断提交任务失败
		// 失败时必须抛异常通知调用方：任务根本没有被接收。
		// 不能再造一个"空任务"立刻执行来返回默认值，那样调用方会把默认值当成真实结果（静默丢任务）
		if (!notFull_.wait_for(lock, std::chrono::seconds(1),
			[&]()->bool {
				return !isPoolRunning_ || taskQue_.size() < (size_t)taskQueMaxThreshHold_;
			}))
		{
			throw std::runtime_error("submitTask: task queue is full, task rejected");
		}

		// 等待会释放锁，这期间线程池可能已经被析构
		if (!isPoolRunning_)
			throw std::runtime_error("submitTask: thread pool is not running");

		// 如果有空余，把任务放入任务队列中
		// taskQue_.emplace(sp);
		// using Task = std::function<void()>;
		taskQue_.emplace([task]() {(*task)();});
		taskSize_++;

		// 自动调节：由池内策略按"任务总数 vs 线程数"自己补线程（见 autoGrowLocked）。
		// cached 模式保持原来的行为：任务数超过空闲线程数时补一个线程。
		bool createdThread = false;
		if (autoTune_)
		{
			createdThread = (autoGrowLocked() > 0);
		}
		else if (poolMode_ == PoolMode::MODE_CACHED
			&& taskSize_ > idleThreadSize_
			&& curThreadSize_ < threadSizeThreshHold_)
		{
			// 创建新的线程对象
			auto ptr = std::make_unique<Thread>([this](int id) { threadFunc(id); });
			int threadId = ptr->getId();
			threads_.emplace(threadId, std::move(ptr));
			try
			{
				threads_.at(threadId)->start();
			}
			catch (...)
			{
				// 线程起不来：从线程列表里摘掉。否则它永远不会执行 threadFunc、永远不会 erase 自己，
				// 析构时 exitCond_ 永远等不到 threads_ 清空（永久挂死）
				threads_.erase(threadId);
				throw;
			}
			// 修改线程个数相关的变量（持锁修改，和取任务/回收线程用同一把锁）
			curThreadSize_++;
			idleThreadSize_++;
			createdThread = true;
		}

		// 通知要在释放锁之前发。MinGW 8.1 自带的 winpthreads 在
		// "notify 不持锁 + wait 线程正在挂起" 同时发生时，pthread_cond_broadcast
		// 会卡死在内部等应答的那一步（实测把 notify 移到锁外，生产者线程会永久卡在
		// submitTask 的 notify_all 里）。这是运行库的实现问题，不是这里少加了什么。
		notEmpty_.notify_all();

		// 日志放到锁外：I/O 很慢，持锁打印会把整池线程都堵住
		lock.unlock();
		if (createdThread)
			logLine(">>> create new thread...");

		// 返回任务的Result对象
		return result;
	}

	// 开启线程池
	void start(int initThreadSize = std::thread::hardware_concurrency());

	// 显式关闭线程池：不再接收新任务，再回收所有工作线程。
	// DRAIN（默认）：先把队列里剩下的任务执行完（和以前、和析构的行为一致）。
	// DISCARD：队列里还没开始的任务直接丢弃。被丢弃任务的 future 会以
	//          broken_promise 结束，get() 抛 std::future_error，不会永远等下去；
	//          已经开始执行的任务不受影响，shutdown 仍然等它们跑完。
	// 幂等：重复调用、以及从未 start 过的池子都可以安全调用；后到的策略不覆盖先到的。
	// 注意：不能在任务函数内部调用——它要等所有工作线程退出，而调用者自己就是其中一个。
	void shutdown(ShutdownPolicy policy = ShutdownPolicy::DRAIN);

	// 等待当前已经提交的任务全部执行完（队列为空，且没有任务正在执行）。
	// 不停止线程池：wait() 返回后仍然可以继续 submitTask。
	// 没启动或已经 shutdown 时立即返回（此时没有任务会被执行）。
	void wait();

	// 暂停线程池：工作线程不再从队列里取新任务，正在执行的任务会跑完。
	// 暂停期间任务照常入队（队列满时仍按 1s 超时规则抛异常），等 resume() 后继续执行。
	// 幂等；线程池未启动或已经 shutdown 时抛 std::logic_error。
	void pause();

	// 恢复线程池：唤醒工作线程继续取任务。幂等；没有暂停时调用什么也不做。
	void resume();

	// 当前是否处于暂停状态
	bool isPaused() const;

	// 打开/关闭线程池的自动调节（默认关闭，保持 0.10.0 的行为）。
	// 打开后由线程池自己决定线程数，调用方不再需要 resize()：
	// - 扩容：待执行 + 正在执行的任务数超过当前线程数时立即补线程（上限 threadSizeThreshHold_）；
	// - 缩容：整个池子空闲超过 AUTO_TUNE_IDLE_TIMEOUT_MS 后，每隔 AUTO_TUNE_SHRINK_INTERVAL_MS
	//   回收一个空闲线程，最低保留 AUTO_TUNE_MIN_THREADS 个；
	// - 暂停期间不缩容；启动前后都可以调用，运行中切换会在一个采样周期内生效。
	void setAutoTune(bool on);

	// 自动调节是否开启
	bool isAutoTune() const;

	// 运行时动态调整线程总数（固定 / cached 模式都可用）。
	// - n 大于当前线程数：立刻补建差额线程，显式扩容不受 cached 模式线程上限限制；
	// - n 小于当前线程数：多余的空闲线程自行退出，正在执行的任务跑完再退；
	//   忙碌期间实际线程数可能暂时高于 n，等任务做完后收敛；
	// - n 同时成为 cached 模式自动扩缩的基准线程数，缩小后不会被自动扩回去。
	// n 必须 >= 1；未启动或已 shutdown 时抛 std::logic_error。
	// 开启自动调节（setAutoTune(true)）后抛 std::logic_error：线程数交给池内策略，两套策略互斥。
	void resize(int n);

	// 获取线程池当前的运行状态快照（队列长度、运行中/空闲线程数、累计完成任务数等）。
	// 在锁内一次性读取，是一次一致的快照；只读，不会打断正在执行的任务。
	ThreadPoolStats stats() const;

	// 并行地对 [begin, end) 中的每个下标执行一次 func(i)，阻塞到全部完成。
	// chunkSize <= 0 时自动分块：块数约为“线程数 × 4”，块大小至少 1。
	// 任意一块抛异常时，等其余块都结束后，再把第一个异常重新抛出。
	// 注意：不能在任务函数内部调用（会等待自己所在的线程，可能自等待死锁）。
	template <typename Func>
	void parallel_for(int begin, int end, Func&& func, int chunkSize = 0)
	{
		if (begin >= end)
			return;

		int workers = 1;
		std::size_t window = 1;
		{
			std::lock_guard<std::mutex> lock(taskQueMtx_);
			if (curThreadSize_ > 0)
				workers = curThreadSize_;
			if (taskQueMaxThreshHold_ > 0)
				window = static_cast<std::size_t>(taskQueMaxThreshHold_);
		}

		const int total = end - begin;
		int chunk = chunkSize;
		if (chunk <= 0)
		{
			chunk = total / (workers * 4);
			if (chunk < 1)
				chunk = 1;
		}

		std::deque<std::future<void>> pending;
		std::exception_ptr firstError;

		// 同时挂起的任务数不超过队列容量：submitTask 在队列满时只等 1 秒就抛异常，
		// 这里提前回收最早的 future，既不会把队列塞爆，也不需要重试。
		auto collect = [&firstError](std::future<void>& f) {
			try
			{
				f.get();
			}
			catch (...)
			{
				if (!firstError)
					firstError = std::current_exception();
			}
		};

		for (int pos = begin; pos < end; pos += chunk)
		{
			const int last = (end - pos > chunk) ? pos + chunk : end;
			try
			{
				pending.push_back(submitTask([&func, pos, last]() {
					for (int i = pos; i < last; ++i)
						func(i);
					}));
			}
			catch (...)
			{
				if (!firstError)
					firstError = std::current_exception();
				break; // 提交失败（如池子已停止）：不再投递剩余块
			}

			while (pending.size() > window)
			{
				collect(pending.front());
				pending.pop_front();
			}
		}

		while (!pending.empty())
		{
			collect(pending.front());
			pending.pop_front();
		}

		if (firstError)
			std::rethrow_exception(firstError);
	}

	// 等待若干个 future 完成（只等，不取结果；传入的 future 必须有效）。
	template <typename... Futures>
	static void wait_all(Futures&... futures)
	{
		(futures.wait(), ...);
	}

	ThreadPool(const ThreadPool&) = delete;
	ThreadPool& operator=(const ThreadPool&) = delete;

private:
	// 线程池内部的日志：整行拼完再一次性输出，并由独立的互斥量串行化。
	// 注意：绝不能在持有 taskQueMtx_ 时调用——std::cout 是很慢的 I/O，
	// 拿着"取任务"的锁打印会把整池线程都堵住；而且多个线程的 << 片段会互相穿插，
	// 以前输出里出现 "3tid:..." 就是主线程的输出插进了工作线程日志的中间。
	static std::mutex& logMutex();

	template <typename... Ts>
	static void logLine(Ts&&... parts)
	{
		std::lock_guard<std::mutex> lock(logMutex());
		((std::cout << parts), ...); // C++17 折叠表达式：按顺序把每个参数写进同一行
		std::cout << std::endl;
	}

	// 定义线程函数
	void threadFunc(int threadid);

	// 自动调节的扩容：调用者必须持有 taskQueMtx_；返回本次新建的线程数
	int autoGrowLocked();

	// 检查pool的运行状态
	bool checkRunningState() const
	{
		return isPoolRunning_;
	}

private:
	std::unordered_map<int, std::unique_ptr<Thread>> threads_; // 线程列表

	int initThreadSize_;  // 初始的线程数量
	int threadSizeThreshHold_; // 线程数量上限阈值
	// 下面三个计数由 taskQueMtx_ 保护：读写都在锁内。
	// 不用 atomic 的原因：它们要和任务队列、线程列表保持一致，
	// 光有原子性并不能让"读计数 -> 决定要不要建线程 -> 改计数"这组操作整体原子。
	int curThreadSize_;	// 记录当前线程池里面线程的总数量
	int idleThreadSize_; // 记录空闲线程的数量

	// Task任务 =》 函数对象
	using Task = std::function<void()>;
	std::queue<Task> taskQue_; // 任务队列
	int taskSize_; // 任务的数量（由 taskQueMtx_ 保护）
	int runningTaskSize_; // 正在执行的任务数量（由 taskQueMtx_ 保护，wait() 用来判断还有没有任务在跑）
	std::uint64_t completedTaskSize_; // 从启动以来执行完成的任务总数（由 taskQueMtx_ 保护，只增不减）
	int taskQueMaxThreshHold_;  // 任务队列数量上限阈值

	mutable std::mutex taskQueMtx_; // 保证任务队列的线程安全（isPaused() 这类 const 查询也要加锁）
	std::condition_variable notFull_; // 表示任务队列不满
	std::condition_variable notEmpty_; // 表示任务队列不空
	std::condition_variable exitCond_; // 等到线程资源全部回收
	std::condition_variable idleCond_; // wait() 等队列空且没有正在执行的任务

	PoolMode poolMode_; // 当前线程池的工作模式
	std::atomic_bool isPoolRunning_; // 表示当前线程池的启动状态
	bool shutdownDone_; // 是否已经显式 shutdown（由 taskQueMtx_ 保护，关停后不允许再 start）
	bool isPaused_; // 暂停标志：true 时工作线程不取新任务（由 taskQueMtx_ 保护）
	int shrinkTarget_; // resize() 的缩容目标（0 表示没有缩容请求；由 taskQueMtx_ 保护）

	// 自动调节的状态（由 taskQueMtx_ 保护）
	bool autoTune_; // 是否启用内部自动调节
	std::chrono::steady_clock::time_point autoTuneLastActive_; // 最近一次"有活干"的时间（取到任务或任务完成时更新）
	std::chrono::steady_clock::time_point autoTuneLastShrink_; // 上一次自动缩容的时间
};

#include "detail/thread_pool_impl.h"

#endif
