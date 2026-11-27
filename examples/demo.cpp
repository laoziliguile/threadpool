// threadpool_demo.cpp : 线程池示例程序，演示提交任务、取回结果，以及任务队列满时的异常处理。
//

#include <iostream>
#include <thread>
#include <future>
#include <chrono>
#include <utility>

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


/*
如何能让线程池提交任务更加方便
1. pool.submitTask(sum1, 10, 20);
   pool.submitTask(sum2, 1 ,2, 3);
   submitTask:可变参模板编程

2. 我们自己造了一个Result以及相关的类型，代码挺多
    C++11 线程库   thread   packaged_task(function函数对象)  async 
   使用future来代替Result节省线程池代码
*/

int sum1(int a, int b)
{
    this_thread::sleep_for(chrono::seconds(2));
    // 比较耗时
    return a + b;
}
int sum2(int a, int b, int c)
{
    this_thread::sleep_for(chrono::seconds(2));
    return a + b + c;
}

// 提交任务，并统一处理"队列满"时的异常：
// submitTask 现在在任务没被接收时会抛异常，失败时这里返回一个无效的 future，用 valid() 判断
template <typename Func, typename... Args>
future<int> submit_checked(ThreadPool& pool, Func&& func, Args&&... args)
{
    try
    {
        return pool.submitTask(std::forward<Func>(func), std::forward<Args>(args)...);
    }
    catch (const exception& e)
    {
        cerr << "提交任务失败: " << e.what() << endl;
        return future<int>();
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
    ThreadPool pool;
    // pool.setMode(PoolMode::MODE_CACHED);
    pool.start(2);

    // 求和 [b, e]，用来演示"提交 lambda 当任务"
    auto rangeSum = [](int b, int e) -> int {
        int sum = 0;
        for (int i = b; i <= e; i++)
            sum += i;
        return sum;
        };

    future<int> r1 = submit_checked(pool, sum1, 1, 2);
    future<int> r2 = submit_checked(pool, sum2, 1, 2, 3);
    future<int> r3 = submit_checked(pool, rangeSum, 1, 100);
    future<int> r4 = submit_checked(pool, rangeSum, 1, 100);
    // 任务队列上限是 TASK_MAX_THRESHHOLD（threadpool.h 里是 2），
    // 第 5 个任务提交时队列已满，submitTask 会抛异常，这里会明确打印一条失败信息，
    // 而不是像以前那样悄悄塞一个"默认值"给调用方。
    future<int> r5 = submit_checked(pool, rangeSum, 1, 100);

    // 按提交顺序取结果：r1、r2 各睡 2 秒，r3 之后是纯计算任务，整体耗时约 4 秒
    if (r1.valid()) cout << r1.get() << endl;
    if (r2.valid()) cout << r2.get() << endl;
    if (r3.valid()) cout << r3.get() << endl;
    if (r4.valid()) cout << r4.get() << endl;
    if (r5.valid()) cout << r5.get() << endl;
}
