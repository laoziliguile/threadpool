#ifndef THREADPOOL_DETAIL_TASK_BINDER_H
#define THREADPOOL_DETAIL_TASK_BINDER_H

#include <cstddef>
#include <functional>
#include <tuple>
#include <type_traits>
#include <utility>

// 推导任务函数（Func 用 Args... 调用时）的返回类型。
// 用 std::invoke_result_t（C++17）而不是 decltype(func(args...))：后者里的 func 和 args
// 都是具名变量（左值），任务函数只接受右值参数时会推导失败；而且它按 f(args...) 的语法推导，
// 成员函数指针 / 成员数据指针根本编不过。invoke_result_t 按 std::invoke 的规则推导，两者都对。
template <typename Func, typename... Args>
using TaskResult = std::invoke_result_t<Func, Args...>;

// 把"任务函数 + 实参"打包成一个可以稍后调用的对象，交给 packaged_task 执行。
// 不直接用 std::bind 的原因：bind 在调用时把保存的参数都当左值传进去，
// 任务函数只接受右值参数（比如 void f(std::string&&)）、或者参数只能移动时就用不了。
// 这里用 tuple 保存参数，调用时按调用点上的值类别原样转发回去。
template <typename Func, typename... Args>
class TaskBinder
{
	using Fn = typename std::decay<Func>::type;
public:
	TaskBinder(Func&& func, Args&&... args)
		: func_(std::forward<Func>(func))
		, args_(std::forward<Args>(args)...)
	{}

	auto operator()() -> TaskResult<Func, Args...>
	{
		return callWith(std::index_sequence_for<Args...>{});
	}

private:
	template <std::size_t... I>
	auto callWith(std::index_sequence<I...>) -> TaskResult<Func, Args...>
	{
		// 用 std::invoke 调用：普通函数、函数对象、成员函数指针、成员数据指针都走同一条路径。
		// 参数仍逐个 std::forward，保证"左值进左值出，右值进右值出"。
		return std::invoke(func_, std::forward<Args>(std::get<I>(args_))...);
	}

	Fn func_;
	std::tuple<typename std::decay<Args>::type...> args_;
};

#endif
