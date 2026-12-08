// ThreadPool 的非模板成员函数定义。
// 不单独使用：只在 thread_pool.h 的类定义之后被包含一次，
// 让类声明保持可读，同时把较长的方法体集中在这里。
#ifndef THREADPOOL_DETAIL_THREAD_POOL_IMPL_H
#define THREADPOOL_DETAIL_THREAD_POOL_IMPL_H

inline void ThreadPool::start(int initThreadSize)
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

	// 自动调节的计时从"启动完成"开始算
	autoTuneLastActive_ = std::chrono::steady_clock::now();
	autoTuneLastShrink_ = autoTuneLastActive_;
}

inline void ThreadPool::shutdown(ShutdownPolicy policy)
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

	// 关停优先于暂停：清掉暂停标志，否则暂停中的 worker 不取任务，
	// shutdown 会等一个永远不会被清空的队列（死等）。
	isPaused_ = false;

	// DISCARD：把还没被取走的任务整队丢掉。
	// 每个任务析构时会销毁自己的 packaged_task，对应 future 变成 broken_promise，
	// 调用方 get() 会抛 std::future_error——这正是"任务被丢弃"该有的可见结果。
	// 已经取走的任务（runningTaskSize_）管不到，它们会跑完，下面的等待会等它们退出。
	if (policy == ShutdownPolicy::DISCARD)
	{
		std::queue<Task> discarded;
		taskQue_.swap(discarded);
		taskSize_ = 0;
	}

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

inline void ThreadPool::wait()
{
	std::unique_lock<std::mutex> lock(taskQueMtx_);
	idleCond_.wait(lock, [this]() -> bool {
		return !isPoolRunning_ || (taskQue_.empty() && runningTaskSize_ == 0);
	});
}

inline void ThreadPool::pause()
{
	// 没启动 / 已关停时没有工作线程可暂停，直接报错，避免"暂停成功但根本没生效"
	std::lock_guard<std::mutex> lock(taskQueMtx_);
	if (!isPoolRunning_)
		throw std::logic_error("pause: thread pool is not running");

	// 只改标志：工作线程各自醒来时会重新检查条件，看到暂停就继续睡；
	// 已经取到任务的线程会把当前任务跑完，这就是"暂停不打断执行中的任务"。
	isPaused_ = true;
}

inline void ThreadPool::resume()
{
	std::lock_guard<std::mutex> lock(taskQueMtx_);
	if (!isPaused_)
		return;

	isPaused_ = false;

	// 队列里可能堆着暂停期间提交的任务，叫醒工作线程开始取。
	// 和别处一样把 notify 放在锁内（见 submitTask 里关于 winpthreads 的说明）
	notEmpty_.notify_all();
}

inline bool ThreadPool::isPaused() const
{
	std::lock_guard<std::mutex> lock(taskQueMtx_);
	return isPaused_;
}

inline void ThreadPool::setAutoTune(bool on)
{
	std::lock_guard<std::mutex> lock(taskQueMtx_);
	if (autoTune_ == on)
		return;
	autoTune_ = on;
	// 计时重置：刚打开时不要立刻判定"已经空闲很久"
	autoTuneLastActive_ = std::chrono::steady_clock::now();
	autoTuneLastShrink_ = autoTuneLastActive_;
	// 原来不带超时的 wait 需要被叫醒来切换等待方式（带超时的采样循环）
	notEmpty_.notify_all();
	notFull_.notify_all();
}

inline bool ThreadPool::isAutoTune() const
{
	std::lock_guard<std::mutex> lock(taskQueMtx_);
	return autoTune_;
}

// 自动调节的扩容规则：待执行 + 正在执行的任务数超过当前线程数，说明活比人多，
// 一次补到够用为止（上限 threadSizeThreshHold_）。
// 调用者必须持有 taskQueMtx_；返回本次新建的线程数。
inline int ThreadPool::autoGrowLocked()
{
	int created = 0;
	const std::size_t demand = static_cast<std::size_t>(taskSize_ + runningTaskSize_);
	while (demand > static_cast<std::size_t>(curThreadSize_)
		&& curThreadSize_ < threadSizeThreshHold_)
	{
		auto ptr = std::make_unique<Thread>([this](int id) { threadFunc(id); });
		int threadId = ptr->getId();
		threads_.emplace(threadId, std::move(ptr));
		try
		{
			threads_.at(threadId)->start();
		}
		catch (...)
		{
			// 线程起不来：摘掉它，否则析构会等不到它 erase 自己（永久挂死）
			threads_.erase(threadId);
			throw;
		}
		curThreadSize_++;
		idleThreadSize_++;
		created++;
	}
	return created;
}

inline void ThreadPool::resize(int n)
{
	if (n <= 0)
		throw std::invalid_argument("resize: thread count must be positive");

	std::unique_lock<std::mutex> lock(taskQueMtx_);
	if (!isPoolRunning_)
		throw std::logic_error("resize: thread pool is not running");

	// 线程数已交给池内策略，不允许再手工指定（两套策略同时改线程数只会互相打架）
	if (autoTune_)
		throw std::logic_error("resize: auto tune is enabled");

	// 基准线程数跟着改：cached 模式的自动扩缩、空闲回收都以它为准，
	// 缩小之后不会又被自动扩回去
	initThreadSize_ = n;
	// 显式扩容优先于 cached 模式的上限：把上限抬到至少 n，
	// 否则之后按负载自动增长时会被旧上限卡住
	if (threadSizeThreshHold_ < n)
		threadSizeThreshHold_ = n;

	// 扩容：持锁补建差额线程（和 submitTask 里按需建线程用的是同一把锁）
	while (curThreadSize_ < n)
	{
		auto ptr = std::make_unique<Thread>([this](int id) { threadFunc(id); });
		int threadId = ptr->getId();
		threads_.emplace(threadId, std::move(ptr));
		try
		{
			threads_.at(threadId)->start();
		}
		catch (...)
		{
			threads_.erase(threadId);
			throw;
		}
		curThreadSize_++;
		idleThreadSize_++;
	}

	// 缩容：只给空闲线程一个目标，让它们自己退出。
	// 正在执行任务的线程看不到这个目标（要等任务跑完、回到取任务循环才会检查），
	// 所以缩容不会打断任务；忙碌期间实际线程数可能暂时高于 n。
	if (curThreadSize_ > n)
		shrinkTarget_ = n;
	else
		shrinkTarget_ = 0;

	// 唤醒空闲线程检查缩容目标；和别处一样把 notify 放在锁内
	notEmpty_.notify_all();
}

inline ThreadPoolStats ThreadPool::stats() const
{
	std::lock_guard<std::mutex> lock(taskQueMtx_);
	ThreadPoolStats s;
	s.queuedTasks = static_cast<std::size_t>(taskSize_);
	s.runningTasks = static_cast<std::size_t>(runningTaskSize_);
	s.idleThreads = static_cast<std::size_t>(idleThreadSize_);
	s.totalThreads = static_cast<std::size_t>(curThreadSize_);
	s.completedTasks = completedTaskSize_;
	s.isRunning = isPoolRunning_;
	s.isPaused = isPaused_;
	s.autoTune = autoTune_;
	return s;
}

inline std::mutex& ThreadPool::logMutex()
{
	static std::mutex mtx;
	return mtx;
}

inline void ThreadPool::threadFunc(int threadid)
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

			// 队列空要等；暂停时队列非空也要等 resume()（cached 模式每秒醒一次，顺便做空闲回收）。
			// 已经停止但队列里还有任务时，会跳出这个 while 继续取任务——
			// 析构等待的是"线程全部退出"，所以剩下的任务会被执行完，
			// 不会出现任务被静默丢弃、调用方的 future 永远不 ready 的情况。
			while (taskQue_.size() == 0 || isPaused_)
			{
				// 线程池要结束，回收线程资源
				if (!isPoolRunning_)
				{
					// 已停止但队列还有任务：忽略暂停标志，先把剩下的任务取完再退出
					// （shutdown() 会清掉暂停标志，这里只是兜底，避免卡在暂停上永远等）
					if (taskQue_.size() > 0)
						break;

					// 这里只做"要退出"的标记，真正的 erase、计数、notify 放到锁外、
					// 而且放到日志之后做（见下面）：析构函数是用 threads_.empty() 判断
					// 线程是否全部退出的，只有让 erase 成为本线程的最后一个动作，
					// 才不会出现"析构已经返回、本线程却还在 std::cout 里"的窗口
					exiting = true;
					// curThreadSize_ 当场减掉：等到锁外收尾再减的话，
					// 多个线程会同时看到同一个旧计数，收尾时就会多减
					curThreadSize_--;
					break;
				}

				// resize() 要求缩容：线程数超过目标时，本线程空闲退出。
				// 同样必须在锁内当场减计数（原因见上），否则多个线程
				// 按同一个旧计数判断，会把线程数缩到目标以下
				if (shrinkTarget_ > 0 && curThreadSize_ > shrinkTarget_)
				{
					reaped = true;
					curThreadSize_--;
					break;
				}

				if (autoTune_ || poolMode_ == PoolMode::MODE_CACHED)
				{
					// 自动调节时用短周期采样；cached 模式沿用 1 秒的检查间隔
					const auto sample = autoTune_
						? std::chrono::milliseconds(AUTO_TUNE_SAMPLE_INTERVAL_MS)
						: std::chrono::seconds(1);
					if (std::cv_status::timeout == notEmpty_.wait_for(lock, sample))
					{
						if (autoTune_)
						{
							// 自动调节的缩容规则：整个池子完全空闲（没人执行、队列也空）
							// 且空转超过 AUTO_TUNE_IDLE_TIMEOUT_MS，就逐个回收空闲线程；
							// 两次回收之间至少隔 AUTO_TUNE_SHRINK_INTERVAL_MS，避免来回抖动。
							// 暂停期间不缩：暂停是临时状态，恢复后还要干活。
							const auto now = std::chrono::steady_clock::now();
							if (!isPaused_
								&& taskSize_ == 0
								&& runningTaskSize_ == 0
								&& curThreadSize_ > AUTO_TUNE_MIN_THREADS
								&& now - autoTuneLastActive_ >= std::chrono::milliseconds(AUTO_TUNE_IDLE_TIMEOUT_MS)
								&& now - autoTuneLastShrink_ >= std::chrono::milliseconds(AUTO_TUNE_SHRINK_INTERVAL_MS))
							{
								// 和 cached 回收一样：锁内当场减计数，避免多个线程按旧计数多减
								reaped = true;
								curThreadSize_--;
								autoTuneLastShrink_ = now;
								break;
							}
						}
						else
						{
							auto now = std::chrono::high_resolution_clock().now();
							auto dur = std::chrono::duration_cast<std::chrono::seconds>(now - lastTime);
							if (dur.count() >= THREAD_MAX_IDLE_TIME
								&& curThreadSize_ > initThreadSize_)
							{
								// 开始回收当前线程：只做标记，erase/notify 统一放到锁外、
								// 日志之后收尾。计数当场减掉：空闲超时的线程可能同时醒来，
								// 都按同一个旧计数判断就会把线程收得比 initThreadSize_ 还少
								reaped = true;
								curThreadSize_--;
								break;
							}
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
				autoTuneLastActive_ = std::chrono::steady_clock::now(); // 自动调节：有活了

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
				// 这个线程此刻是空闲的，退出前把空闲计数还回去（curThreadSize_ 在决定退出时已减掉）
				idleThreadSize_--;

				// 缩容目标已达成：清掉请求，否则之后新补建的线程一空闲就会被当成"多余"的
				if (shrinkTarget_ > 0 && curThreadSize_ <= shrinkTarget_)
					shrinkTarget_ = 0;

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
			completedTaskSize_++; // 任务真正执行完了才计数（DISCARD 丢掉的任务不算）
			runningTaskSize_--;
			idleThreadSize_++;
			autoTuneLastActive_ = std::chrono::steady_clock::now(); // 自动调节：刚刚干完活
			// 自动调节：队列里还有积压就补线程（有线程刚空出来，通常不会触发）
			if (autoTune_)
				autoGrowLocked();
			idleCond_.notify_all(); // 最后一个任务结束时唤醒 wait()
		}
		lastTime = std::chrono::high_resolution_clock().now(); // 更新线程执行完任务的时间
	}
}

#endif
