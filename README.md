# threadpool

一个用 C++17 写的 header-only 线程池：固定 / 动态两种模式，`submitTask` 返回 `std::future`，
队列满会明确报错而不是静默丢任务，析构时会把已接收的任务排空。

**平台**：Windows（MinGW GCC 16.2 / UCRT）+ Linux（GCC 15.2、Clang 14）均已验证。

## 特性

- **header-only**：只依赖标准库，公共入口仍然是 `include/threadpool/threadpool.h`（内部按组件拆成多个头文件，见目录结构）。
- **两种模式**：`MODE_FIXED`（固定线程数）/ `MODE_CACHED`（任务多时扩容、空闲超时回收）。
- **任意可调用对象**：lambda、函数指针、成员函数指针、`std::function`、带移动语义的参数都支持。
- **返回值语义完整**：支持 `void`、引用返回（`std::future<int&>`）、不可默认构造的返回类型。
- **明确的错误语义**：队列满、未启动、重复配置都会抛异常（见下表），不会静默失败。
- **优雅关闭**：`shutdown()` 先停止接单，再让 worker 把队列里已有的任务执行完；析构等价于 `shutdown()`。
  `wait()` 只等已提交的任务跑完，不关闭池子，返回后还能继续提交。
- **批量并行**：`parallel_for(begin, end, f)` 自动分块并行执行并阻塞到全部完成；`wait_all(f1, f2, ...)` 一次等齐多个 future。
- **任务组**：`TaskGroup` 把一组任务绑成一次 join 的单元——`group.submit(f, args...)` 随便提交，`group.wait()` 等全部完成并重抛第一个异常；任务组出作用域时也会等（析构即 join）。
- **暂停 / 恢复**：`pause()` 停止取新任务（正在执行的任务不打断），`resume()` 恢复；暂停期间提交的任务照常入队，恢复后按提交顺序执行。暂停中 `shutdown()` 会先恢复再排空队列，不会丢任务。
- **关闭策略**：`shutdown(ShutdownPolicy::DRAIN)`（默认）先把队列里剩下的任务执行完；`shutdown(ShutdownPolicy::DISCARD)` 直接丢弃还没开始的任务，对应 future 以 `broken_promise` 结束（`get()` 抛 `std::future_error`），正在执行的任务仍会跑完。
- **线程安全**：所有共享状态由 `taskQueMtx_` 保护；计数不再使用"看起来安全"的裸原子变量。
- **可体检**：CTest 16 项回归 + ThreadSanitizer 脚本（见 [tests/tsan/README.md](tests/tsan/README.md)）。
- **运行统计**：`stats()` 一次拿到队列长度、运行中/空闲线程数、累计完成任务数以及运行/暂停标志；锁内读取，字段相互一致。
- **动态线程数**：`resize(n)` 运行时调整线程总数——扩容立刻补建，缩容让空闲线程自行退出（正在执行的任务不打断），固定 / cached 模式都可用。
- **自动调节**：`setAutoTune(true)` 后线程数由池内策略决定——活比人多就立刻补线程，整池空闲一段时间后逐个回收，暂停期间不缩容；调用方不需要自己算 `n`。

## 快速开始

```cpp
#include <threadpool/threadpool.h>

int main()
{
    ThreadPool pool;
    pool.start(4);                                   // 4 个 worker

    auto f = pool.submitTask([](int a, int b) {      // 任意可调用对象 + 任意参数
        return a + b;
    }, 1, 2);

    pool.wait();                                     // 等已提交的任务跑完；池子还能继续用
    int v = f.get();

    pool.shutdown();                                 // 显式关闭：排空队列并回收线程（析构也会做）
    return v == 3 ? 0 : 1;
}
```

任务组：把一批任务当成一个整体来等，出作用域即 join：

```cpp
TaskGroup group(pool);
for (int i = 0; i < 100; ++i)
    group.submit([i] { /* 处理第 i 项 */ });
group.wait();      // 全部完成；任意任务抛出的异常在这里重抛
```

用 CMake 集成（推荐）：

```cmake
add_subdirectory(third_party/threadpool)   # 或者安装后 find_package(threadpool CONFIG REQUIRED)
target_link_libraries(myapp PRIVATE threadpool::threadpool)
```

示例程序 `examples/demo.cpp` 依次演示提交任务、暂停/恢复、两种关闭策略：

```bash
cmake --preset debug
cmake --build --preset debug
./build/debug-Linux/examples/threadpool_demo     # Windows 是 build\debug-Windows\examples\threadpool_demo.exe
```

## 构建与测试

需要 CMake ≥ 3.20 和一个支持 C++17 的编译器。

```bash
cmake --preset debug          # 配置（Ninja，构建到 build/debug-<系统名>）
cmake --build --preset debug  # 编译
ctest --preset debug          # 跑测试
```

或者一条命令：

```bash
bash scripts/test.sh          # Debug；传 release / tsan 切换 preset
```

### ThreadSanitizer

```bash
cmake --preset tsan
cmake --build --preset tsan
ctest --preset tsan
```

Linux 上也可以直接用 [tests/tsan/run_tsan.sh](tests/tsan/run_tsan.sh)（支持 `CXX=g++` 或 `CXX=clang++`）。

> Windows 的 MinGW 不支持 TSan，所以 TSan 体检放到 WSL/Linux 做；Windows 侧用 CTest 跑功能回归。

## 目录结构

```
.
├── CMakeLists.txt              # 库目标 + 安装/导出规则
├── CMakePresets.json           # debug / release / tsan 三套预设
├── include/threadpool/
│   ├── threadpool.h            # 汇总头：保持 #include <threadpool/threadpool.h> 不变
│   ├── thread_pool.h           # ThreadPool 类声明 + 模板成员（submitTask/parallel_for/wait_all）
│   ├── task_group.h            # TaskGroup
│   └── detail/
│       ├── config.h            # 默认参数常量（队列上限、线程上限、空闲回收时间）
│       ├── thread.h            # 线程包装（start/detach、全局自增 id）
│       ├── task_binder.h       # TaskResult / TaskBinder（打包可调用对象与实参）
│       └── thread_pool_impl.h  # ThreadPool 的非模板成员定义（start/shutdown/wait/threadFunc）
├── examples/
│   └── demo.cpp                # 示例：提交任务、暂停/恢复、动态调整线程数、自动调节、DRAIN/DISCARD
├── tests/
│   ├── c_series_test.cpp        # 生命周期 / 计数 / cached 扩缩容
│   ├── d_series_test.cpp        # 日志与通知不持锁、行为等价
│   ├── lifecycle_api_test.cpp   # 启动/关闭/暂停等 API 语义
│   ├── p0_lifecycle_test.cpp    # restart / double start / start(0) / 队列满
│   ├── b56_types_test.cpp       # 跨 TU 链接 + 各种返回类型
│   ├── b56_types_lib.cpp        # b56 的第二个翻译单元
│   ├── parallel_for_test.cpp    # parallel_for 分块、异常、边界
│   ├── task_group_test.cpp      # TaskGroup 等待/异常/复用/线程安全
│   ├── pause_resume_test.cpp    # 暂停/恢复语义
│   ├── shutdown_policy_test.cpp # DRAIN / DISCARD 关闭策略
│   ├── stats_test.cpp           # 运行统计快照
│   ├── resize_test.cpp          # 动态线程数（resize）
│   ├── auto_tune_test.cpp       # 自动调节（setAutoTune）
│   ├── support/check.h          # 场景测试共用的小断言工具
│   └── tsan/                    # TSan 说明与一键脚本
├── cmake/threadpoolConfig.cmake.in
└── scripts/test.sh
```

## API 摘要

| 接口 | 说明 |
| --- | --- |
| `void start(int n = hardware_concurrency())` | 启动 `n` 个 worker；`n <= 0` 抛 `std::invalid_argument`；重复调用直接返回 |
| `auto submitTask(F, Args&&...) -> std::future<R>` | 提交任务，`R` 由可调用对象推导 |
| `void setMode(PoolMode)` | `MODE_FIXED`（默认）/ `MODE_CACHED`；启动后调用抛 `std::logic_error` |
| `void setTaskQueMaxThreshHold(size_t)` | 任务队列上限；启动后调用抛 `std::logic_error` |
| `void setThreadSizeThreshHold(size_t)` | cached 模式的线程数上限；启动后调用抛 `std::logic_error` |
| `void shutdown(ShutdownPolicy policy = DRAIN)` | 显式关闭：停止接单并回收线程。`DRAIN` 先把队列里剩下的任务执行完；`DISCARD` 丢弃队列里还没开始的任务（future 变 `broken_promise`），运行中的任务仍跑完。幂等，未启动也可调用 |
| `ShutdownPolicy` | `DRAIN`（默认，析构同样用它）/ `DISCARD` |
| `void wait()` | 等待当前已提交的任务全部执行完，不关闭线程池；返回后仍可继续 `submitTask` |
| `void pause()` | 暂停取新任务：正在执行的任务会跑完，暂停期间提交的任务只入队不执行；幂等；未启动或已 `shutdown()` 时抛 `std::logic_error` |
| `void resume()` | 恢复取任务，唤醒所有等待中的 worker；幂等；未暂停或已 `shutdown()` 时是空操作 |
| `bool isPaused() const` | 当前是否处于暂停状态 |
| `ThreadPoolStats stats() const` | 运行状态快照：队列长度、运行中/空闲/总线程数、累计完成任务数、`isRunning`/`isPaused`/`autoTune`；锁内一次性读取，`shutdown()` 后仍可调用 |
| `void resize(int n)` | 运行时把线程数调整到 `n`：扩容立刻补建；缩容让多余的空闲线程自行退出（正在执行的任务不打断，忙碌期间实际线程数可能暂时高于目标）；同时作为 cached 模式的基准线程数。`n <= 0` 抛 `std::invalid_argument`，未启动或已 `shutdown()` 抛 `std::logic_error`；开启自动调节后调用抛 `std::logic_error` |
| `void setAutoTune(bool on)` | 打开/关闭自动调节：由线程池按负载自己扩缩线程，不需要调用方传 `n`；启动前后都可以调用，运行中切换在一个采样周期内生效；默认关闭 |
| `bool isAutoTune() const` | 自动调节是否开启 |
| `void parallel_for(int begin, int end, F f, int chunkSize = 0)` | 对 `[begin, end)` 的每个下标并行执行 `f(i)`，阻塞到全部完成；`chunkSize <= 0` 时自动分块；异常在全部块结束后重新抛出 |
| `static void wait_all(Futures&...)` | 等待若干个 future 完成（只等不取结果） |
| `TaskGroup(pool)` / `group.submit(f, args...)` | 任务组：把一组任务绑成一次 join 的单元，返回值被丢弃；线程安全，可从多个线程同时提交 |
| `group.wait()` / `group.size()` | 等组内任务全部完成并重抛第一个异常（之后可复用）；`size()` 是还没被 `wait()` 收走的任务数 |

常量：`TASK_MAX_THRESHHOLD = 2`（示例值，生产环境应调大）、`THREAD_MAX_THRESHHOLD = 1024`、`THREAD_MAX_IDLE_TIME = 60s`。

### 错误语义

| 场景 | 行为 |
| --- | --- |
| 队列满（等待 1s 仍无空位） | 抛 `std::runtime_error("submitTask: task queue is full, task rejected")` |
| 未启动 / 已停止时提交 | 抛 `std::runtime_error("submitTask: thread pool is not running")` |
| `start(n <= 0)` | 抛 `std::invalid_argument("start: thread count must be positive")` |
| 启动后调用 setter | 抛 `std::logic_error("<setter>: the pool has already started")` |
| 已 `shutdown()` 后再 `start()` | 抛 `std::logic_error("start: the pool has been shut down")` |

## 设计说明

- **一把锁 + 四个条件变量**：`taskQueMtx_` 保护任务队列与所有计数；`notEmpty_` 唤醒空闲 worker，
  `notFull_` 唤醒被队列满挡住的提交者，`exitCond_` 让 `shutdown()` / 析构等待所有 worker 退出，
  `idleCond_` 让 `wait()` 等“队列空且没有任务正在执行”。
- **通知持锁**：`notify_all()` 一律在锁内发出。MinGW 8.1 的 winpthreads 在"通知不持锁 + waiter 正在挂起"
  的并发窗口里会卡死（本项目实际踩过），锁内通知是保守且正确的选择。
- **日志单独一把锁**：`logLine()` 用独立的 `logMutex` 保证整行原子，且绝不在持有 `taskQueMtx_` 时调用，
  避免 I/O 把 worker 串行化。
- **计数由锁保护**：`curThreadSize_ / idleThreadSize_ / taskSize_` 都是普通 `int`，放在 `taskQueMtx_` 临界区里，
  不再用"原子但彼此不一致"的写法。

## 已知限制

- 不支持"析构与 `submitTask` 并发"：对象生命周期由调用方保证（测试里也是先 `join` 提交线程再销毁池子）。
- `shutdown()` / `wait()` 不能在任务函数内部调用：它们要等自己所在的 worker 结束，会自等待死锁。
- `TaskGroup::wait()` 与任务组析构同理，也不能在任务函数内部调用；析构里等待时任务异常会被吞掉，要观察异常必须显式 `wait()`。
- `parallel_for()` 同样是阻塞的：不要在任务函数里嵌套调用（线程数不足时可能自等待死锁）。
- 队列满是非阻塞语义（1 秒超时后抛异常），不提供背压等待。
- 没有优先级、定时任务、任务取消与 work stealing —— 见下面的路线图。

## 路线图

- [x] `shutdown()` / `wait()` 显式生命周期接口（0.4.0 完成）
- [x] `wait_all` / `parallel_for`（0.5.0 完成）
- [x] 任务组（task group）：一组任务共享一个完成信号（0.6.0 完成）
- [ ] 定时任务 `submit_after(delay, f)`
- [ ] 任务取消（C++20 `std::stop_token` 或自定义 cancel token）
- [ ] 运行时统计（提交/完成/拒绝数、队列长度快照）
- [ ] work stealing（多队列，大改）

## 许可

[MIT](LICENSE)
