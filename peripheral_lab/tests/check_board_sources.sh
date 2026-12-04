#!/usr/bin/env bash
# check_board_sources.sh — 板端源文件的主机语法/类型检查。
#
# 这不能替代交叉编译，但它能抓出「忘了 include」「参数类型不对」
# 「返回值用错」这类错误——在 SDK 环境装好之前，这是唯一的编译级防线。
#
# 做法：用 tests/sdk_stub/ 里的「签名级替身头文件」代替 RT-Thread 与
# audio_server 的真头文件（真头文件在 MinGW 上会撞 libc 冲突），
# LVGL 用 SDK 里的真实源码头文件。
#
# 用法：
#   ./check_board_sources.sh
#   SDK=/d/SiFli-SDK/v2.5.1 CC=/d/vscode/mingw/mingw64/bin/gcc.exe ./check_board_sources.sh
set -u

cd "$(dirname "$0")" || exit 1

CC="${CC:-gcc}"
SDK="${SDK:-D:/SiFli-SDK/v2.5.1}"
LVGL="$SDK/external/lvgl_v9"

if [ ! -d "$LVGL" ]; then
    echo "跳过：找不到 LVGL（$LVGL）"
    echo "设置 SDK 环境变量指向 SiFli SDK 根目录，例如："
    echo "  SDK=/d/SiFli-SDK/v2.5.1 ./check_board_sources.sh"
    exit 0
fi

FLAGS="-std=c11 -fsyntax-only -Wall -Wextra -Werror
       -DLV_KCONFIG_IGNORE -DLV_CONF_INCLUDE_SIMPLE
       -I./sdk_stub -I./include -I../src -I../src/focus -I$LVGL"

fail=0
for f in focus_model focus_store focus_store_flash focus_chime \
         focus_app focus_ui focus_main; do
    printf '%-20s ' "$f"
    # shellcheck disable=SC2086
    if out=$("$CC" $FLAGS "../src/focus/$f.c" 2>&1); then
        echo "OK"
    else
        echo "FAIL"
        echo "$out" | head -20
        fail=1
    fi
done

if [ "$fail" -eq 0 ]; then
    echo
    echo "全部板端源文件语法检查通过"
else
    echo
    echo "存在语法/类型错误"
fi
exit "$fail"
