# TSan（ThreadSanitizer）体检说明

## 结论先说

**这份线程池代码在 TSan 下是干净的**：GCC 15.2 与 clang 14 两个 TSan 实现跑全部用例都是 0 报警。

GCC 11.4 当初刷的上百条报警是**它自带 libtsan 的已知误报**（原因见「根因」），
GCC 15.2 已修复：升级后同一份源码、同一批用例全部 0 报警。

## 环境

- WSL2 Ubuntu 22.04，glibc 2.35
- g++ **15.2.0**（`ppa:ubuntu-toolchain-r/test`，2026 装上后已是 WSL 默认 `g++`）
- g++ 11.4.0（系统自带，保留可切回，`update-alternatives --config g++`）
- clang++ 14.0.0
- 两个 TSan 都需要关闭 ASLR 才能跑（否则报 `FATAL: ThreadSanitizer: unexpected memory mapping`）：
  `setarch $(uname -m) -R ./程序`

## 跑法

```bash
# 默认体检脚本（clang++；也可以 CXX=g++ bash tests/tsan/run_tsan.sh 用 GCC 15）
bash tests/tsan/run_tsan.sh

# 手动跑单个用例
g++     -std=c++17 -fsanitize=thread -g -O1 -I include tests/c_series_test.cpp -o tests/tsan/bin/c_series_gcc
setarch $(uname -m) -R ./tests/tsan/bin/c_series_gcc
```

## 实测结果（同一份源码，三个 TSan 实现）

| 用例 | GCC 11.4 | GCC 15.2 | clang 14 | 程序本身结果 |
| --- | --- | --- | --- | --- |
| tests/c_series_test.cpp | 约 140 条 | **0** | 0 | `C SERIES OK` |
| tests/d_series_test.cpp | 约 100 条 | **0** | 0 | `D SERIES OK` |
| tests/b56_types_test.cpp | 0 | 0 | 0 | `B5+B6 OK` |
| tests/p0_lifecycle_test.cpp ×4 | — | **0** | 0 | `RESTART/DOUBLE START/START0/FULL OK` |
| tests/tsan/fp_repro.cpp | 5 条 | **0** | 0 | `fp_repro done` |

## 根因：GCC 11 的 libtsan 少一个拦截器

libstdc++ 在 glibc ≥ 2.30 上会把 `std::condition_variable::wait_for / wait_until`（steady_clock）
实现成 `pthread_cond_clockwait`（头文件开关 `_GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT`，GCC 11 的头文件里为 1）。

GCC 11 的 libtsan **没有拦截 `pthread_cond_clockwait`**，于是它看不到「等待时释放互斥锁、醒来重新加锁」，
误以为互斥锁一直被持有：
1. 下一次 `lock()` 被报 `double lock of a mutex`；
2. 之后这把锁保护的访问全被报 `data race`，而报告里连读方写方都标着 `(mutexes: write M12)` ——
   同一把锁却仍报竞争，这正是 mutex 状态在 TSan 内部错乱的典型特征。

clang ≥ 12 与 GCC 15 的 TSan 都已补上该拦截器，所以同一份源码 0 报警。

- google/sanitizers issue #1259：<https://github.com/google/sanitizers/issues/1259>
- 修复提交：<https://github.com/llvm/llvm-project/commit/0e2585c8>

## GCC 15 抓到的一个真问题（已修）

换到 GCC 15 后，`c_series_test.cpp` 稳定剩 1 条报警，而且**是真的**：

- 写方：主线程 `pool.reset()`（`std::unique_ptr` 的 reset，改的是 main 栈上的指针本身）
- 读方：4 个提交线程里的 `pool->submitTask(...)`（`unique_ptr::operator->` 读同一个指针）

测试原本是「边提交边析构」，这既是对 `unique_ptr` 本身的读写竞争，也意味着对象销毁后还有线程在
调成员函数 —— 是 UB。线程池不承诺支持「析构与 submitTask 并发」，所以改测试：
`stop = true;` 之后先 `join()` 所有提交线程，再 `pool.reset()`。
改完 GCC 15 也是 0 报警，Windows 上 8/8 回归照旧通过。

（clang 14 当初没报这条，是因为优化后指针读取被提到循环外，恰好躲开了竞争窗口 —— 不是它更强。）

## 证据链（当初怎么排除「假阳性」的）

1. **只有真正进入等待的用例才报警**：`b56_types_test` 虽然也调用 `submitTask`，但队列不满，
   谓词立即为真，`wait_for` 根本没睡 —— 0 报警；cached 模式用例让 worker 真的阻塞在
   `notEmpty_.wait_for(60s)` 上 —— 报警。
2. **同一份源码换 TSan 实现就干净**：clang-14 全绿。
3. **最小复现与本项目逻辑无关**：`tests/tsan/fp_repro.cpp` 只用标准库 + 本线程池，
   `start(1)` 后睡 20ms 让 worker 进入 `wait_for` 再析构 —— GCC 11 稳定 5 条、GCC 15 与 clang 都是 0 条。
4. 把池子放堆上（`make_unique`）时不复现、放栈上稳定复现；给析构加 sleep 也不消失 ——
   与代码执行顺序无关，只与「是否走到 `wait_for`」有关。

## 建议

- 现在 WSL 默认 `g++` 就是 15.2，直接 `g++ -fsanitize=thread` 即可；也可以 `CXX=g++ bash tests/tsan/run_tsan.sh`。
- 想切回旧编译器：`sudo update-alternatives --config g++`（还有 `g++-11`）。
- Windows 那边（MinGW GCC 16.2）不支持 TSan，功能测试仍用 `bash scripts/test.sh`（CTest）。

## 一键体检

```bash
bash tests/tsan/run_tsan.sh                 # clang++（默认）
CXX=g++ bash tests/tsan/run_tsan.sh         # GCC 15
```

覆盖 c_series、d_series、b56、p0 四种模式与 fp_repro，共 8 个用例；
每个用例按「退出码 + 警告条数」判定，任何一条 TSan 警告都会判 FAIL，末行 `TSAN SUMMARY: 0 failed` 即全部干净。
