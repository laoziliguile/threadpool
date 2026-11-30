# 更新日志

本项目版本号遵循 [语义化版本](https://semver.org/lang/zh-CN/)：`MAJOR.MINOR.PATCH`。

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
