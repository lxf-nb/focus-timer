#!/usr/bin/env bash
# run_host_tests.sh — 在 PC 上跑纯逻辑与存储层的单元测试。
#
# 不需要开发板、不需要 SiFli SDK、不需要交叉工具链。
# 这是手册 7.1「先验证独立逻辑，再验证模块接口，最后上板」的第一层。
#
# 用法：
#   ./run_host_tests.sh              # 用 PATH 里的 gcc
#   CC=/d/vscode/mingw/mingw64/bin/gcc.exe ./run_host_tests.sh
#
# 退出码：0 = 全部通过；非 0 = 有失败（可直接接进 CI）。
set -u

cd "$(dirname "$0")" || exit 1

CC="${CC:-gcc}"
CFLAGS="-std=c11 -Wall -Wextra -Werror -O1 -g"
INC="-I../src/focus"
SRC=../src/focus
OUT=build_host
mkdir -p "$OUT"

fail=0
run_one() {
    local name="$1"; shift
    local exe="$OUT/$name.exe"
    printf '\n=== %s ===\n' "$name"
    if ! "$CC" $CFLAGS $INC "$@" -o "$exe"; then
        echo "编译失败: $name"
        fail=1
        return
    fi
    if ! "./$exe"; then
        echo "测试失败: $name"
        fail=1
    fi
}

run_one focus_model_test focus_model_test.c "$SRC/focus_model.c"
run_one focus_store_test focus_store_test.c "$SRC/focus_store.c"

printf '\n'
if [ "$fail" -eq 0 ]; then
    echo "全部主机测试通过"
else
    echo "存在失败项"
fi
exit "$fail"
