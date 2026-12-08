# 更新日志

本项目版本号遵循 [语义化版本](https://semver.org/lang/zh-CN/)：`MAJOR.MINOR.PATCH`。

## [0.11.0] - 2026-12-08

### 新增

- `ThreadPool::setAutoTune(bool)` / `isAutoTune()`：打开后线程数由线程池自己决定，调用方不再需要计算 `n`。扩容按“待执行 + 正在执行的任务数”补线程（上限 `threadSizeThreshHold_`）；缩容在整个池子空闲 500ms 后逐个回收空闲线程（每 200ms 一个），最低保留 1 个；暂停期间不缩容。
- `ThreadPoolStats::autoTune`：快照里能看到自动调节是否开启。
- `setThreadSizeThreshHold()` 改为任何模式都保存线程数上限（原来只在 cached 模式生效），自动调节复用它。
- 新增 `tests/auto_tune_test.cpp`（8 组、24 条断言），CTest 用例增至 16 个；示例新增第 6 段演示自动调节。

### 语义

- `setAutoTune` 启动前后都可以调用，运行中切换在一个采样周期内生效。
- 打开自动调节后 `resize()` 抛 `std::logic_error`：线程数交给池内策略，两套策略互斥。
- 默认关闭，0.11.0 之前的用法行为完全不变。

## [0.10.0] - 2026-12-08

### 新增

- `ThreadPool::resize(int n)`：运行时动态调整线程总数。扩容立刻补建差额线程（显式扩容不受 cached 模式的线程上限限制）；缩容让多余的空闲线程自行退出，正在执行的任务不会被打断，忙碌期间实际线程数可能暂时高于目标。
- `resize()` 同时更新 cached 模式的基准线程数（`initThreadSize_`），缩容后不会被自动扩回去；扩容时会把线程上限抬到至少 `n`。
- 新增 `tests/resize_test.cpp`（7 组、27 条断言），CTest 用例增至 15 个。

### 修复

- cached 模式空闲回收可能“收过头”：多个线程同时超时醒来时都按同一个旧计数判断，可能把线程数收得比目标还少。现在在锁内当场减计数，收尾阶段不再重复减。
- `shutdown()` 的线程退出路径同样改为锁内当场减计数。

## [0.9.0] - 2026-12-08

### 新增

- `ThreadPoolStats` 与 `ThreadPool::stats()`：一次拿到队列长度、正在执行的任务数、空闲/总线程数、累计完成任务数，以及 `isRunning` / `isPaused` 标志。
- `completedTasks` 只统计真正执行完的任务：`DISCARD` 丢弃的任务不计入；任务内部抛出的异常也算完成（异常由 `future` 重抛）。
- 新增 `tests/stats_test.cpp`（9 组断言），CTest 用例增至 14 个。

### 语义

- `stats()` 在 `taskQueMtx_` 锁内一次性读取，返回相互一致的快照；查询不阻塞任务执行，`shutdown()` 之后仍可调用。
- `completedTasks` 单调递增，`shutdown()` 不清零。

## [0.8.0] - 2026-12-08

### 新增

- `ShutdownPolicy`：关闭策略。`shutdown()` 默认 `DRAIN`（排空队列，行为与之前一致）；`shutdown(ShutdownPolicy::DISCARD)` 直接丢弃队列里还没开始的任务，正在执行的任务仍会跑完再退出。
- 被 `DISCARD` 丢弃的任务，其 `future` 以 `broken_promise` 结束：`get()` 抛 `std::future_error`，不会永远阻塞，调用方可以明确知道任务没被执行。
- 新增 `tests/shutdown_policy_test.cpp`（8 组断言），CTest 用例增至 13 个。
- 示例程序 `examples/demo.cpp` 重写：依次演示提交任务、暂停/恢复、DRAIN 与 DISCARD 两种关闭策略。

### 语义

- `shutdown()` 幂等；已经关停后再调用（无论什么策略）立即返回，后到的策略不覆盖先到的。
- 关停时卡在"队列满"上的提交者会收到 `std::runtime_error`（未运行），不会把任务塞进已经没人执行的池子。

## [0.7.0] - 2026-12-08

### 新增

- `pause()` / `resume()` / `isPaused()`：暂停与恢复。暂停只阻止 worker 取新任务，正在执行的任务会跑完；暂停期间提交的任务照常进入队列，恢复后按提交顺序执行。
- 暂停中调用 `shutdown()` 会先清掉暂停标志再排空队列，避免 worker 卡在暂停上、析构永远等不到线程退出。
- 新增 `tests/pause_resume_test.cpp`（8 组断言），CTest 用例增至 12 个。

### 语义

- `pause()` 幂等；线程池未启动或已 `shutdown()` 时抛 `std::logic_error`。
- `resume()` 幂等；未暂停或已 `shutdown()` 时是空操作。
- `isPaused()` 需要与 `pause()` / `resume()` 串行使用才可靠（状态读取与其它操作并发时没有额外保证）。

## [0.6.1] - 2026-12-05

### 重构

- `threadpool.h` 按组件拆成 7 个头文件：`threadpool.h`（汇总入口）、`thread_pool.h`（ThreadPool 类声明与模板成员）、`task_group.h`（TaskGroup），以及 `detail/{config,thread,task_binder,thread_pool_impl}.h`。
- `ThreadPool` 的 `start` / `shutdown` / `wait` / `threadFunc` / `logMutex` 定义移到 `detail/thread_pool_impl.h`，类里只保留签名，单文件行数从 735 降到约 330。
- 公共 include 路径与所有 API 不变，`#include <threadpool/threadpool.h>` 照旧可用。
- README 目录结构更新。

## [0.6.0] - 2026-12-05

### 新增

- `TaskGroup`：任务组。`submit(f, args...)` 提交任务（返回值丢弃），`wait()` 等组内任务全部完成并重抛第一个异常，`size()` 查看未收走的任务数；析构等价于 `wait()`（异常被吞掉，需要观察异常要显式调用）。
- 任务组复用 `TaskBinder` 保存实参，支持 lambda、函数指针、成员函数指针和移动语义参数；内部用互斥量保护待等列表，可从多个线程同时提交。
- 新增 `tests/task_group_test.cpp`（8 组断言），CTest 用例增至 11 个。

### 变更

- `README` 增加任务组用法与 API 说明，路线图中的“任务组”标记完成。

## [0.5.0] - 2026-11-30

### 新增

- `parallel_for(begin, end, f, chunkSize = 0)`：把区间切成若干块并行执行，阻塞到全部完成；自动分块时块数约为“线程数 × 4”。
- `wait_all(f1, f2, ...)`：一次等待多个 future 完成（只等，不取结果）。
- `parallel_for` 内部按队列容量限制同时挂起的任务数，避免“队列满”异常；任何块抛异常都会等其余块结束后再重新抛出。
- 新增 `tests/parallel_for_test.cpp`（9 个断言），CTest 用例增至 10 个。

### 变更

- `threadpool.h` 新增 `<deque>`、`<exception>` 依赖。

## [0.4.0] - 2026-11-27

### 新增

- `shutdown()`：显式关闭线程池——停止接单，等队列里剩下的任务执行完再回收所有线程；幂等，未启动也可调用。
- `wait()`：等待当前已提交的任务全部执行完，不关闭线程池，返回后仍可继续提交。
- 新增 `runningTaskSize_`（正在执行的任务数）与 `idleCond_` 条件变量支撑上述语义；`start()` 在 `shutdown()` 之后抛 `std::logic_error`。
- 新增 `tests/lifecycle_api_test.cpp`，CTest 用例增至 9 个。

## [0.3.0] - 2026-11-27

### 工程化

- 目录重构：`include/threadpool/threadpool.h` + `examples/` + `tests/` + `cmake/`。
- 引入 CMake：`threadpool::threadpool` INTERFACE 目标、安装与 `find_package(threadpool)` 支持。
- 测试接入 CTest（8 个用例：c_series、d_series、b56、p0 ×4、demo）。
- 新增 `CMakePresets.json`（debug / release / tsan）、`scripts/test.sh`、GitHub Actions CI。
- 补充 README、LICENSE（MIT）、`.clang-format`、`.gitignore`。

## [0.2.0] - 2026-11-26

### 正确性

- 修复重建线程池必崩（线程 id 不连续导致 `threads_[i]` 插入空指针）。
- 修复同一池重复 `start()` 导致析构永久挂死。
- 队列满不再静默返回默认值，改为抛 `std::runtime_error`。
- `start(0)` 抛 `std::invalid_argument`，不再出现永不就绪的 future。
- 静态 `generateId_` 改为函数内 `static std::atomic_int`，消除多 TU 链接冲突。
- `submitTask` 用 `TaskBinder` 替代 `std::bind`，支持引用返回、不可默认构造类型与移动语义参数。
- 析构持锁停止接单、唤醒全部 worker，并等待队列排空。
- worker 计数（`curThreadSize_ / idleThreadSize_`）改为锁内普通 int，消除计数不一致。
- 启动后调用 setter 由静默失效改为抛 `std::logic_error`。
- 修复退出日志与析构的先后顺序导致的 `0xC0000374` 堆损坏。

### 清理

- 日志统一走 `logLine()`，移出任务队列锁，整行原子输出。
- 删除未使用函数/变量，构建开启 `-Wall -Wextra` 且无告警。
- 取任务改为 `std::move(taskQue_.front())`。

## [0.1.0] - 2026-11-24

### 初始版本

- 课程版线程池：FIXED / CACHED 两种模式、`submitTask` 返回 `std::future`。
- 修复源文件编码导致的 Windows 控制台乱码（源文件统一 UTF-8 BOM + 显式字符集参数）。
