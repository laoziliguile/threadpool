// B5 + B6 回归测试
#include <iostream>
#include <memory>
#include <string>
#include <chrono>
#include <threadpool/threadpool.h>

using namespace std;

int g_value = 7;
int& getRef() { return g_value; }

struct NoDefault
{
    explicit NoDefault(int v) : v_(v) {}
    int v_;
};

// 只接受右值参数的函数对象：旧的 decltype(func(args...)) 推导不出来
struct RvalueOnly
{
    int operator()(std::string&& s) const { return (int)s.size(); }
};

int run_in_pool(int n);   // 定义在 b56_lib.cpp，另一个翻译单元

int main()
{
    // B5：跨 TU 链接（能走到这里就说明没有 multiple definition）
    cout << "other TU -> " << run_in_pool(21) << endl;

    ThreadPool pool;
    pool.start(2);

    // B6-1：返回引用
    auto r1 = pool.submitTask(getRef);
    int& ref = r1.get();
    cout << "ref = " << ref << " same object: " << (&ref == &g_value) << endl;

    // B6-2：返回没有默认构造函数的类型
    auto r2 = pool.submitTask([] { return NoDefault(42); });
    cout << "NoDefault = " << r2.get().v_ << endl;

    // B6-3：返回只能移动的类型
    auto r3 = pool.submitTask([] { return std::make_unique<int>(99); });
    cout << "unique_ptr = " << *r3.get() << endl;

    // B6-4：返回 void
    auto r4 = pool.submitTask([] {});
    r4.get();
    cout << "void ok" << endl;

    // B6-5：函数对象只接受右值参数
    auto r5 = pool.submitTask(RvalueOnly(), std::string("hello"));
    cout << "rvalue-only = " << r5.get() << endl;

    // B6-6：右值引用参数的任务函数（普通函数）
    auto r6 = pool.submitTask([](std::string&& s) { return s + "!"; }, std::string("world"));
    cout << "string&& = " << r6.get() << endl;

    // B6-7：只能移动的实参（TaskBinder 本身变成 move-only）
    auto r7 = pool.submitTask([](std::unique_ptr<int> p) { return *p; }, std::make_unique<int>(5));
    cout << "unique_ptr arg = " << r7.get() << endl;

    // B6-8：左值引用参数
    std::string s = "ab";
    auto r8 = pool.submitTask([](std::string& r) { return (int)r.size(); }, s);
    cout << "string& arg = " << r8.get() << endl;

    cout << "B5+B6 OK" << endl;
    return 0;
}
