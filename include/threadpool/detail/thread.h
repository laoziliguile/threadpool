#ifndef THREADPOOL_DETAIL_THREAD_H
#define THREADPOOL_DETAIL_THREAD_H

#include <atomic>
#include <functional>
#include <thread>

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

#endif
