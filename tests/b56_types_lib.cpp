// B5 验证用：第二个翻译单元，也包含 threadpool.h。
// 修复前 threadpool.h 里 `int Thread::generateId_ = 0;` 会让两个 TU 都定义一次，
// 链接时报 multiple definition of `Thread::generateId_`。
#include <threadpool/threadpool.h>

int run_in_pool(int n)
{
    ThreadPool p;
    p.start(1);
    return p.submitTask([n] { return n * 2; }).get();
}
