// 回归测试：P0 修复验证（B1 重建崩溃 / B2 重复启动挂死 / B3 start(0) 挂死 / B4 队列满静默丢任务）
#include <iostream>
#include <string>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <threadpool/threadpool.h>

using namespace std;

static int mode_restart()
{
    // 同一进程里先后建两个池
    {
        ThreadPool p;
        p.start(1);
        cout << "pool1 -> " << p.submitTask([] { return 1; }).get() << endl;
    }
    {
        ThreadPool p;
        p.start(2);
        cout << "pool2 -> " << p.submitTask([] { return 2; }).get() << endl;
    }
    // 同时存在两个池
    ThreadPool a, b;
    a.start(1);
    b.start(1);
    cout << "poolA -> " << a.submitTask([] { return 3; }).get() << endl;
    cout << "poolB -> " << b.submitTask([] { return 4; }).get() << endl;
    cout << "RESTART OK" << endl;
    return 0;
}

static int mode_double()
{
    ThreadPool p;
    p.start(2);
    p.start(2);   // 以前：析构永久挂死
    p.start(2);
    cout << "after double start -> " << p.submitTask([] { return 42; }).get() << endl;
    cout << "DOUBLE START OK" << endl;
    return 0;     // p 析构必须正常返回
}

static int mode_start0()
{
    ThreadPool p;
    bool threw = false;
    try
    {
        p.start(0);
    }
    catch (const invalid_argument& e)
    {
        threw = true;
        cout << "start(0) threw: " << e.what() << endl;
    }
    if (!threw)
    {
        cout << "FAIL: start(0) did not throw" << endl;
        return 1;
    }
    // 失败后池仍可正常启动
    p.start(1);
    cout << "start(1) after reject -> " << p.submitTask([] { return 7; }).get() << endl;
    cout << "START0 OK" << endl;
    return 0;
}

static int mode_full()
{
    ThreadPool p;      // TASK_MAX_THRESHHOLD == 2
    p.start(1);
    int accepted = 0, rejected = 0;
    for (int i = 0; i < 5; ++i)
    {
        try
        {
            auto f = p.submitTask([] {
                this_thread::sleep_for(chrono::seconds(2));
                return 100;
            });
            (void)f;
            ++accepted;
        }
        catch (const runtime_error& e)
        {
            ++rejected;
            cout << "rejected #" << i << ": " << e.what() << endl;
        }
    }
    cout << "accepted=" << accepted << " rejected=" << rejected << endl;
    if (rejected == 0)
    {
        cout << "FAIL: queue full never rejected" << endl;
        return 1;
    }
    cout << "FULL OK" << endl;
    return 0;
}

int main(int argc, char** argv)
{
    string mode = (argc > 1) ? argv[1] : "";
    if (mode == "restart") return mode_restart();
    if (mode == "double")  return mode_double();
    if (mode == "start0")  return mode_start0();
    if (mode == "full")    return mode_full();
    cout << "usage: test restart|double|start0|full" << endl;
    return 2;
}
