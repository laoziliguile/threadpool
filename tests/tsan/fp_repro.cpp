// GCC 11 libtsan 假阳性最小复现（与本项目逻辑无关，只用到标准库）
// 现象：condition_variable::wait_for 之后，同一对象里的 mutex 会被报 "double lock"，
//       随后所有本该由这把锁保护的访问都被报 data race。
// 根因见 tests/tsan/README.md：libstdc++ 在 glibc>=2.30 用 pthread_cond_clockwait，
// 而 GCC 11 的 libtsan 没有该函数的 interceptor。clang-14 的 TSan 已修复，跑同一份源码 0 报警。
#include <threadpool/threadpool.h>
#include <chrono>
#include <cstdio>
#include <thread>
using namespace std;
using namespace std::chrono;

int main()
{
    {
        ThreadPool pool;
        pool.setMode(PoolMode::MODE_CACHED);
        pool.start(1);
        // 给 worker 一点时间进入 notEmpty_.wait_for(...)：这是触发假阳性的关键
        this_thread::sleep_for(milliseconds(20));
    } // 析构：置停止标志 + notify + 等线程退出
    printf("fp_repro done\n");
    return 0;
}
