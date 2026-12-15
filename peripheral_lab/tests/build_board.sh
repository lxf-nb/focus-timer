#!/usr/bin/env bash
#
# build_board.sh — 一键板端编译（Windows / MSYS bash）
#
# 解决两个坑，这两个坑不解决就编不过：
#   1. 工作区路径含中文（E:\嵌入式期末），SDK 的 building.py 用 open(...,'w')
#      写 build_*/Kconfig 时没指定编码，Windows 默认 GBK；kconfiglib 按 UTF-8 读
#      → "Malformed utf-8 in 'build_.../Kconfig'"。解法：PYTHONUTF8=1。
#   2. 环境没激活时 SIFLI_SDK 为空、scons 和 arm-none-eabi-gcc 都不在 PATH。
#      解法：source 一次 SDK 的 export.sh。
#
# 用法：
#   ./build_board.sh                 # 增量编译
#   ./build_board.sh clean           # 先 clean 再编
#   SDK=/d/SiFli-SDK/v2.5.1 ./build_board.sh
#   BOARD=sf32lb52-lchspi-ulp ./build_board.sh
#
set -u

SDK="${SDK:-D:/SiFli-SDK/v2.5.1}"
BOARD="${BOARD:-sf32lb52-lchspi-ulp}"
PROJ="$(cd "$(dirname "$0")/../project" && pwd)"

if [ ! -f "$SDK/export.sh" ]; then
    echo "ERROR: 找不到 $SDK/export.sh" >&2
    echo "      用 SDK=/path/to/sifli-sdk 指定 SDK 根目录" >&2
    exit 1
fi

# 1. 激活 SDK 环境（export.sh 必须被 source，不能直接执行）
#    两个坑：
#    (a) export.sh 内部用 "$@" 解析自己的参数；被 source 时 "$@" 是**本脚本**的
#        位置参数，会把 "clean" 之类传进去 → `sdk_env.py: error: unrecognized
#        arguments: clean`。所以 source 前先把参数清空，source 后恢复。
#    (b) MSYS 下把 source 的输出重定向到 /dev/null，末尾的 `. "$script_path"`
#        会读不到内容，SIFLI_SDK 反而变空。所以不要重定向。
# shellcheck disable=SC1090
_saved_args=("$@")
set --
. "$SDK/export.sh"
set -- "${_saved_args[@]}"
unset _saved_args

if [ -z "${SIFLI_SDK:-}" ]; then
    echo "ERROR: export.sh 执行后 SIFLI_SDK 仍为空" >&2
    echo "      手动执行：. $SDK/export.sh" >&2
    exit 1
fi

# 2. 让 Python 默认用 UTF-8 —— 这是中文路径能编过的关键
export PYTHONUTF8=1

# 3. export.sh 会把 PATH 改写成 Windows 形式（C:\...），MSYS bash 只有在 PATH
#    全是 POSIX 形式时才会自动转换。混合形式会导致 tail/ls/scons 全部找不到。
#    解法：先把 PATH 换成纯 POSIX 拿到 cygpath，再把原 PATH 整体转成 /c/... 形式。
_saved_path="$PATH"
export PATH="/usr/bin:/bin"
export PATH="/usr/bin:/bin:$(cygpath -p -u "$_saved_path")"
unset _saved_path

cd "$PROJ" || exit 1

if [ "${1:-}" = "clean" ]; then
    echo "==> clean"
    scons --board="$BOARD" -c >/dev/null 2>&1
fi

echo "==> build $BOARD"
scons --board="$BOARD" -j8 2>&1 | tail -30
rc=${PIPESTATUS[0]}

if [ $rc -ne 0 ]; then
    echo ""
    echo "编译失败（exit=$rc）。完整日志：" >&2
    echo "  scons --board=$BOARD -j8 > build.log 2>&1" >&2
    exit $rc
fi

echo ""
echo "==> 产物"
ls -la "build_${BOARD}_hcpu/main.bin" "build_${BOARD}_hcpu/main.elf" 2>/dev/null
