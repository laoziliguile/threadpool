#ifndef THREADPOOL_DETAIL_CONFIG_H
#define THREADPOOL_DETAIL_CONFIG_H

// 线程池的默认参数。生产环境里 TASK_MAX_THRESHHOLD 通常要调大（示例 demo 故意用 2 来演示拒绝路径）。
const int TASK_MAX_THRESHHOLD = 2; // INT32_MAX;
const int THREAD_MAX_THRESHHOLD = 1024;
const int THREAD_MAX_IDLE_TIME = 60; // 单位：秒

// 自动调节（setAutoTune(true)）的参数
const int AUTO_TUNE_SAMPLE_INTERVAL_MS = 200; // worker 空闲时的采样周期：每隔这么久检查一次要不要缩容
const int AUTO_TUNE_IDLE_TIMEOUT_MS = 500;    // 整个池子完全空闲多久之后才开始缩容
const int AUTO_TUNE_SHRINK_INTERVAL_MS = 200; // 两次自动缩容之间的最小间隔（逐个缩，避免抖动）
const int AUTO_TUNE_MIN_THREADS = 1;          // 自动缩容的下限：至少留一个线程干活

#endif
