#ifndef THREADPOOL_H
#define THREADPOOL_H

#include <iostream>
#include <vector>
#include <queue>
#include <memory>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <unordered_map>
#include <thread>
#include <future>
#include <stdexcept>
#include <utility>
#include <tuple>
#include <type_traits>
#include <chrono>
#include <string>
#include <deque>
#include <exception>

const int TASK_MAX_THRESHHOLD = 2; // INT32_MAX;
const int THREAD_MAX_THRESHHOLD = 1024;
const int THREAD_MAX_IDLE_TIME = 60; // 单位：秒


// 线程池支持的模式
enum class PoolMode
{
	MODE_FIXED,  // 固定数量的线程
	MODE_CACHED, // 线程数量可动态增长
};

// 线程类型
class Thread
{
public:
	// 线程函数对象类型
	using ThreadFunc = std::function<void(int)>;

	// 线程构造
	Thread(ThreadFunc func)
		: func_(func)
		, threadId_(generateId())
	{}
	// 线程析构
	~Thread() = default;

	// 启动线程
	void start()
	{
		// 创建一个线程来执行一个线程函数 pthread_create
		std::thread t(func_, threadId_);  // C++11来说 线程对象t  和线程函数func_
		t.detach(); // 设置分离线程   pthread_detach  pthread_t设置成分离线程
	}

	// 获取线程id
	int getId()const
	{
		return threadId_;
	}
private:
	// 生成线程id。
	// 用函数内的 static 而不是类里的静态成员：头文件被多个 .cpp 包含时，
	// 类外定义 int Thread::generateId_ = 0; 会被每个 TU 各定义一次，
	// 链接时报 multiple definition；函数内 static 全程序只有一份。
	// 用 atomic 保证多线程同时创建线程池时 id 不会重复。
	static int generateId()
	{
		static std::atomic_int id(0);
		return id++;
	}

	ThreadFunc func_;
	int threadId_;  // 保存线程id
};

// 推导任务函数（Func 用 Args... 调用时）的返回类型。
// 用 std::invoke_result_t（C++17）而不是 decltype(func(args...))：后者里的 func 和 args
// 都是具名变量（左值），任务函数只接受右值参数时会推导失败；而且它按 f(args...) 的语法推导，
// 成员函数指针 / 成员数据指针根本编不过。invoke_result_t 按 std::invoke 的规则推导，两者都对。
template <typename Func, typename... Args>
using TaskResult = std::invoke_result_t<Func, Args...>;

// 把"任务函数 + 实参"打包成一个可以稍后调用的对象，交给 packaged_task 执行。
// 不直接用 std::bind 的原因：bind 在调用时把保存的参数都当左值传进去，
// 任务函数只接受右值参数（比如 void f(std::string&&)）、或者参数只能移动时就用不了。
// 这里用 tuple 保存参数，调用时按调用点上的值类别原样转发回去。
template <typename Func, typename... Args>
class TaskBinder
{
	using Fn = typename std::decay<Func>::type;
public:
	TaskBinder(Func&& func, Args&&... args)
		: func_(std::forward<Func>(func))
		, args_(std::forward<Args>(args)...)
	{}

	auto operator()() -> TaskResult<Func, Args...>
	{
		return callWith(std::index_sequence_for<Args...>{});
	}

private:
	template <std::size_t... I>
	auto callWith(std::index_sequence<I...>) -> TaskResult<Func, Args...>
	{
		// 用 std::invoke 调用：普通函数、函数对象、成员函数指针、成员数据指针都走同一条路径。
		// 参数仍逐个 std::forward，保证"左值进左值出，右值进右值出"。
		return std::invoke(func_, std::forward<Args>(std::get<I>(args_))...);
	}

	Fn func_;
	std::tuple<typename std::decay<Args>::type...> args_;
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
		, taskQueMaxThreshHold_(TASK_MAX_THRESHHOLD)
		, poolMode_(PoolMode::MODE_FIXED)
		, isPoolRunning_(false)
		, shutdownDone_(false)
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

	// 设置线程池cached模式下线程阈值
	void setThreadSizeThreshHold(int threshhold)
	{
		if (checkRunningState())
			throw std::logic_error("setThreadSizeThreshHold: the pool has already started");
		if (poolMode_ == PoolMode::MODE_CACHED)
		{
			threadSizeThreshHold_ = threshhold;
		}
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

		// cached模式 任务处理比较紧急 场景：小而快的任务 需要根据任务数量和空闲线程的数量，判断是否需要创建新的线程出来
		bool createdThread = false;
		if (poolMode_ == PoolMode::MODE_CACHED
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
	void start(int initThreadSize = std::thread::hardware_concurrency())
	{
		// 线程数为0时池里根本没有工作线程，提交的任务永远不会被执行，future 会一直阻塞
		if (initThreadSize <= 0)
		{
			throw std::invalid_argument("start: thread count must be positive");
		}

		// 线程列表和计数都归 taskQueMtx_ 管：cached 模式下 submitTask 也会往 threads_ 里加线程，
		// 不持锁改 threads_ 就可能和它并发插入/遍历。新线程会先卡在这把锁上，等 start 返回才开始跑。
		std::lock_guard<std::mutex> lock(taskQueMtx_);

		// 已经 shutdown 过的池子不能再启动：关停时 worker 已全部退出、threads_ 已清空，
		// 允许关了再开就得重新定义这批线程的生命周期，不如直接拒绝。
		if (shutdownDone_)
			throw std::logic_error("start: the pool has been shut down");

		// 防止重复启动（也防止两个线程同时进来启动两次）：
		// 第二次 start 会再建一批线程，并把初始线程数和 curThreadSize_ 重置，线程数直接翻倍。
		// 这里持锁判断，并发的两个 start 也只有一个能进来。
		if (isPoolRunning_)
			return;

		isPoolRunning_ = true;

		// 记录初始线程个数
		initThreadSize_ = initThreadSize;
		curThreadSize_ = 0;

		// 创建线程对象，同时记下每个线程真实的 id
		// Thread 的 id 来自全局自增计数器，不保证是 0..initThreadSize-1，
		// 所以启动时不能按下标 threads_[i] 去取（第二次建池会取到空指针直接崩溃）
		std::vector<int> threadIds;
		threadIds.reserve(static_cast<size_t>(initThreadSize_));
		for (int i = 0; i < initThreadSize_; i++)
		{
			// 创建thread线程对象的时候，把线程函数给到thread线程对象
			auto ptr = std::make_unique<Thread>([this](int id){ threadFunc(id); });
			int threadId = ptr->getId();
			threads_.emplace(threadId, std::move(ptr));
			// threads_.emplace_back(std::move(ptr));
			threadIds.push_back(threadId);
		}

		// 启动所有线程
		for (int threadId : threadIds)
		{
			try
			{
				threads_.at(threadId)->start(); // 需要去执行一个线程函数
			}
			catch (...)
			{
				// 线程起不来（例如系统资源不足）：先把它从线程列表里摘掉，再往上抛。
				// 留在 map 里的 Thread 永远不会执行 threadFunc、永远不会 erase 自己，
				// 析构时 exitCond_ 会一直等不到 threads_ 清空（永久挂死）。
				threads_.erase(threadId);
				throw;
			}
			curThreadSize_++;   // 只有真正跑起来的线程才算进总数
			idleThreadSize_++;  // 记录初始空闲线程的数量
		}
	}

	// 显式关闭线程池：不再接收新任务，把队列里剩下的任务执行完，再回收所有工作线程。
	// 幂等：重复调用、以及从未 start 过的池子都可以安全调用。
	// 注意：不能在任务函数内部调用——它要等所有工作线程退出，而调用者自己就是其中一个。
	void shutdown()
	{
		std::unique_lock<std::mutex> lock(taskQueMtx_);

		// 已经关闭过：如果另一个线程正在执行 shutdown，就陪它一起等到线程退干净
		if (shutdownDone_)
		{
			exitCond_.wait(lock, [this]() -> bool { return threads_.empty(); });
			return;
		}

		// 先置停止标志，再唤醒所有等待者。标志必须和任务队列用同一把锁：
		// 否则提交线程可能刚检查完"还在运行"，这里已经看到 threads_ 为空返回，
		// 提交线程随后又建了一个新线程（访问已销毁的对象）。
		shutdownDone_ = true;
		isPoolRunning_ = false;

		// notEmpty_：worker 看到停止标志后，把队列里剩下的任务取完再退出
		// notFull_：卡在队列满上的提交者醒来后看到停止标志，抛异常
		// idleCond_：wait() 的等待者直接返回
		notEmpty_.notify_all();
		notFull_.notify_all();
		idleCond_.notify_all();

		// worker 只在"已停止 + 队列空"时退出，所以 threads_ 清空
		// 等价于队列里的任务全部执行完、所有线程都已退出
		exitCond_.wait(lock, [this]() -> bool { return threads_.empty(); });
	} 

	// 等待当前已经提交的任务全部执行完（队列为空，且没有任务正在执行）。
	// 不停止线程池：wait() 返回后仍然可以继续 submitTask。
	// 没启动或已经 shutdown 时立即返回（此时没有任务会被执行）。
	void wait()
	{
		std::unique_lock<std::mutex> lock(taskQueMtx_);
		idleCond_.wait(lock, [this]() -> bool {
			return !isPoolRunning_ || (taskQue_.empty() && runningTaskSize_ == 0);
		});
	}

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
	static std::mutex& logMutex()
	{
		static std::mutex mtx;
		return mtx;
	}

	template <typename... Ts>
	static void logLine(Ts&&... parts)
	{
		std::lock_guard<std::mutex> lock(logMutex());
		((std::cout << parts), ...); // C++17 折叠表达式：按顺序把每个参数写进同一行
		std::cout << std::endl;
	}

	// 定义线程函数
	void threadFunc(int threadid)
	{
		auto lastTime = std::chrono::high_resolution_clock().now();

		// 所有任务必须执行完成，线程池才可以回收所有线程资源
		for (;;)
		{
			Task task;
			// 下面这个内层作用域包住"取任务"的全过程：锁只保护共享数据，
			// 日志、通知、执行任务都在锁外做
			bool exiting = false;   // 线程池停止，本线程要退出
			bool reaped = false;    // cached 模式下空闲超时，本线程被回收

			{
				// 先获取锁
				std::unique_lock<std::mutex> lock(taskQueMtx_);

				// cached模式下，有可能已经创建了很多的线程，但是空闲时间超过60s，应该把多余的线程
				// 结束回收掉（超过initThreadSize_数量的线程要进行回收）
				// 当前时间 - 上一次线程执行的时间 > 60s

				// 队列空才需要等；已经停止但队列里还有任务时会直接跳过这个 while，
				// 继续取任务执行——析构等待的是"线程全部退出"，所以剩下的任务会被执行完，
				// 不会出现任务被静默丢弃、调用方的 future 永远不 ready 的情况。
				// 每一秒中返回一次   怎么区分：超时返回？还是有任务待执行返回
				// 锁 + 双重判断
				while (taskQue_.size() == 0)
				{
					// 线程池要结束，回收线程资源
					if (!isPoolRunning_)
					{
						// 这里只做"要退出"的标记，真正的 erase、计数、notify 放到锁外、
						// 而且放到日志之后做（见下面）：析构函数是用 threads_.empty() 判断
						// 线程是否全部退出的，只有让 erase 成为本线程的最后一个动作，
						// 才不会出现"析构已经返回、本线程却还在 std::cout 里"的窗口
						exiting = true;
						break;
					}

					if (poolMode_ == PoolMode::MODE_CACHED)
					{
						// 条件变量，超时返回了
						if (std::cv_status::timeout ==
							notEmpty_.wait_for(lock, std::chrono::seconds(1)))
						{
							auto now = std::chrono::high_resolution_clock().now();
							auto dur = std::chrono::duration_cast<std::chrono::seconds>(now - lastTime);
							if (dur.count() >= THREAD_MAX_IDLE_TIME
								&& curThreadSize_ > initThreadSize_)
							{
								// 开始回收当前线程：同样只做标记，
								// erase/计数/notify 统一放到锁外、日志之后收尾
								reaped = true;
								break;
							}
						}
					}
					else
					{
						// 等待notEmpty条件
						notEmpty_.wait(lock);
					}
				}

				// 既不是退出也不是被回收，说明确实取到了任务
				if (!exiting && !reaped)
				{
					idleThreadSize_--;

					// 从任务队列种取一个任务出来。用 move：front() 返回的是左值引用，
					// 拷贝会给 std::function 里的捕获对象多做一次拷贝（大对象、仅可移动对象更明显）
					task = std::move(taskQue_.front());
					taskQue_.pop();
					taskSize_--;
					runningTaskSize_++; // 已出队的任务正在执行，wait() 要把它算作未完成

					// 还有剩余任务的话，通知其它线程来取；
					// 通知放在锁内：winpthreads 的 cond 实现在 notify 与 wait 并发时
					// 有不安全的窗口（见 submitTask 里的说明），保守起见和取任务用同一把锁保护
					if (taskQue_.size() > 0)
					{
						notEmpty_.notify_all();
					}
					// 取出一个任务，进行通知，通知可以继续提交生产任务
					notFull_.notify_all();
				}
			} // 就应该把锁释放掉

			// 退出/回收的收尾：先打日志（锁外、整行原子），最后才把自己从 threads_ 里摘掉。
			// 顺序很关键：threads_.empty() 是析构函数判断"所有线程都退干净了"的唯一依据。
			// 如果先 erase 再打印，析构就可能在本线程还在往 std::cout 写的时候返回，
			// 进程随即退出、流对象被销毁 —— 偶发的 0xC0000374 堆损坏就是这么来的。
			if (exiting || reaped)
			{
				logLine("threadid:", std::this_thread::get_id(), " exit!");

				{
					std::lock_guard<std::mutex> lock(taskQueMtx_);
					threads_.erase(threadid);
					// 这个线程此刻是空闲的，退出前把两个计数还回去，否则计数永远比真实线程数大
					idleThreadSize_--;
					curThreadSize_--;
					exitCond_.notify_all();
				}
				return; // 线程函数结束，线程结束
			}

			// 如果依然有剩余任务，继续通知其它得线程执行任务
			// （通知已经在锁内发完了，见上面）

			// 当前线程负责执行这个任务
			if (task != nullptr)
			{
				task(); // 执行function<void()> 
			}

			// 执行完任务又回到空闲状态。计数必须持锁修改：submitTask 在锁内读 idleThreadSize_
			// 决定要不要建新线程，锁外自增会让它读到过期值（cached 模式下就是多建/少建线程）
			{
				std::lock_guard<std::mutex> lock(taskQueMtx_);
				runningTaskSize_--;
				idleThreadSize_++;
				idleCond_.notify_all(); // 最后一个任务结束时唤醒 wait()
			}
			lastTime = std::chrono::high_resolution_clock().now(); // 更新线程执行完任务的时间
		}
	}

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
	int taskQueMaxThreshHold_;  // 任务队列数量上限阈值

	std::mutex taskQueMtx_; // 保证任务队列的线程安全
	std::condition_variable notFull_; // 表示任务队列不满
	std::condition_variable notEmpty_; // 表示任务队列不空
	std::condition_variable exitCond_; // 等到线程资源全部回收
	std::condition_variable idleCond_; // wait() 等队列空且没有正在执行的任务

	PoolMode poolMode_; // 当前线程池的工作模式
	std::atomic_bool isPoolRunning_; // 表示当前线程池的启动状态
	bool shutdownDone_; // 是否已经显式 shutdown（由 taskQueMtx_ 保护，关停后不允许再 start）
};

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
