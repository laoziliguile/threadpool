#!/usr/bin/env bash
# 用 TSan 体检线程池（默认 clang++，也可以 CXX=g++ 用 GCC 15；见 README.md）
set -u
cd "$(dirname "$0")/../.." || exit 1
CXX=${CXX:-clang++}
OUT=tests/tsan/bin
mkdir -p "$OUT"
fails=0
# run_case <名字> <源文件列表（可空格分隔多个）> [程序参数...]
run_case() {
    local name=$1 srcs=$2
    shift 2
    $CXX -std=c++17 -fsanitize=thread -g -O1 -I include $srcs -o "$OUT/$name" || { echo "BUILD FAIL: $name"; fails=$((fails+1)); return; }
    local log="$OUT/$name.log"
    setarch "$(uname -m)" -R "$OUT/$name" "$@" > "$log" 2>&1
    local rc=$?
    local warn
    warn=$(grep -c "WARNING: ThreadSanitizer" "$log")
    local last
    last=$(grep -E "OK|FAIL" "$log" | tail -1)
    if [ "$rc" -ne 0 ] || [ "$warn" -ne 0 ]; then
        echo "FAIL $name (rc=$rc warnings=$warn) ${last:-}"
        fails=$((fails+1))
    else
        echo "ok   $name (warnings=0) ${last:-}"
    fi
}
run_case c_series_tsan  tests/c_series_test.cpp
run_case d_series_tsan  tests/d_series_test.cpp
run_case b56_tsan       "tests/b56_types_test.cpp tests/b56_types_lib.cpp"
for m in restart double start0 full; do
    run_case "p0_$m" tests/p0_lifecycle_test.cpp "$m"
done
run_case fp_repro       tests/tsan/fp_repro.cpp
echo "TSAN SUMMARY: $fails failed"
exit $((fails > 0))
