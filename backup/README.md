# 修复前的老版本（C 系列：并发与计数）

这个目录保存的是「C 系列修复」动手之前的一份快照，用来对照。

| 文件 | 说明 |
| --- | --- |
| `threadpool_before_concurrency_fix.h` | 修复前的线程池头文件 |
| `demo_before_concurrency_fix.cpp` | 修复前的 demo main（当时还没改名，内容是 `线程池项目-最终版.cpp`） |
| `threadpool_demo_v1.exe` | 用修复前源码编译好的可执行文件，可以直接运行对比 |
| `threadpool_concurrency_fix.diff` | 只包含 C 系列改动的 unified diff（215 行） |

## 快照处于哪个阶段

已经包含更早的修复：P0（重建线程池崩溃 / 重复 start 挂死 / 队列满静默丢任务）、
B5（头文件里的静态成员重复定义）、B6（引用、不可默认构造类型的返回）、C++17 迁移。
只差 C 系列：计数不加锁、析构与提交之间的竞态、关停不回收计数、setter 启动后静默失效。

之后又做了 D 系列清理（日志移出锁、未使用代码、`std::move` 取任务），所以现在直接
`diff -u` 会同时看到 C 和 D 的改动；只想看 C 系列的差异，看 `threadpool_concurrency_fix.diff`。

## 怎么对比

```bash
diff -u backup/threadpool_before_concurrency_fix.h include/threadpool/threadpool.h   # C + D 的全部差异
cat backup/threadpool_concurrency_fix.diff                        # 只有 C 系列
```

运行对比：

```bash
./backup/threadpool_demo_v1.exe   # 老版本
./build/debug-Windows/examples/threadpool_demo.exe   # 新版本（CMake 构建产物）
```

demo 跑的是正常路径，两边输出几乎一样；C 系列的差别主要体现在并发提交、析构关停、
cached 模式增长/回收这些压力场景——`tests/c_series_test.cpp` 在老版本上会崩或挂。

## 重新跑测试

```bash
bash scripts/test.sh
# 末行形如：100% tests passed, 0 tests failed out of 8
```
