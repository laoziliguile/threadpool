#ifndef THREADPOOL_DETAIL_CONFIG_H
#define THREADPOOL_DETAIL_CONFIG_H

// 线程池的默认参数。生产环境里 TASK_MAX_THRESHHOLD 通常要调大（示例 demo 故意用 2 来演示拒绝路径）。
const int TASK_MAX_THRESHHOLD = 2; // INT32_MAX;
const int THREAD_MAX_THRESHHOLD = 1024;
const int THREAD_MAX_IDLE_TIME = 60; // 单位：秒

#endif
