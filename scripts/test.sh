#!/usr/bin/env bash
# 一键：配置 + 构建 + 跑全部测试。用法：bash scripts/test.sh [debug|release|tsan]
set -euo pipefail
cd "$(dirname "$0")/.."

preset=${1:-debug}
if [ ! -f "CMakePresets.json" ]; then
	echo "找不到 CMakePresets.json（请在仓库根目录运行）" >&2
	exit 1
fi

cmake --preset "$preset"
cmake --build --preset "$preset"

# TSan 需要关闭 ASLR，否则 GCC/Clang 的 libtsan 会报 unexpected memory mapping
if [ "$preset" = "tsan" ] && command -v setarch >/dev/null 2>&1; then
	setarch "$(uname -m)" -R ctest --preset tsan
else
	ctest --preset "$preset"
fi
