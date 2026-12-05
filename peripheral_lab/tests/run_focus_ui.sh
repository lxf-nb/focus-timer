#!/usr/bin/env bash
# 在主机上渲染 focus_ui.c，输出 PPM 预览图。
#
# 板子没插上时用来看布局：文字溢出、按钮重叠、遮罩没盖满。
# 用的是 src/focus/focus_ui.c 本体 + SDK 里真实的 LVGL v9 源码，
# 所以像素和板上一致（除字体渲染的细微差别）。
#
# 用法：
#   ./run_focus_ui.sh                       # 用默认 SDK 路径
#   SDK=/d/SiFli-SDK/v2.5.1 ./run_focus_ui.sh
#   ./run_focus_ui.sh --png                 # 需要 ImageMagick 的 convert
set -u

cd "$(dirname "$0")" || exit 1

CC="${CC:-gcc}"
SDK="${SDK:-D:/SiFli-SDK/v2.5.1}"
LVGL="$SDK/external/lvgl_v9"
OUT="build_host/focus_ui"
MAKE_PNG=0

for arg in "$@"; do
    case "$arg" in
    --png) MAKE_PNG=1 ;;
    *) echo "未知参数: $arg" >&2; exit 2 ;;
    esac
done

if [ ! -d "$LVGL" ]; then
    echo "找不到 LVGL：$LVGL" >&2
    echo "用 SDK=<SDK 根目录> 指定，例如 SDK=/d/SiFli-SDK/v2.5.1" >&2
    exit 1
fi

mkdir -p "$OUT" || exit 1

FLAGS="-std=c11 -O1 -Wall -Wextra -Werror -DLV_KCONFIG_IGNORE -DLV_CONF_INCLUDE_SIMPLE"
INC="-I./include -I../src -I../src/focus -I$LVGL"

# LVGL 源码编译很慢，按文件哈希缓存 .o，改 UI 时只重编自己那几个文件。
# 排除两类用不上的可选模块（都用 C++ 原始字符串字面量 R"(...)"，
# 本机 MinGW gcc 8.1 的 C 模式编不过）：
#   drivers/opengles   GPU 渲染，我们只用软件渲染
#   libs/gltf          3D 模型，界面里没有
echo "==> 编译 LVGL（首次约 1-2 分钟，之后走缓存）"
objs=""
for f in $(find "$LVGL/src" -name '*.c' \
        | grep -v '/drivers/opengles/' \
        | grep -v '/libs/gltf/' \
        | sort); do
    key=$(printf '%s' "$f$FLAGS$CC" | cksum | cut -d' ' -f1)
    obj="$OUT/lv_$key.o"
    if [ ! -f "$obj" ] || [ "$f" -nt "$obj" ]; then
        $CC $FLAGS $INC -c "$f" -o "$obj" || { echo "编译失败: $f" >&2; exit 1; }
    fi
    objs="$objs $obj"
done

echo "==> 编译 focus_ui 与测试"
$CC $FLAGS $INC -c ../src/focus/focus_ui.c -o "$OUT/focus_ui.o" || exit 1
$CC $FLAGS $INC -c ../src/focus/focus_model.c -o "$OUT/focus_model.o" || exit 1
$CC $FLAGS $INC -c focus_ui_test.c -o "$OUT/focus_ui_test.o" || exit 1

echo "==> 链接"
$CC $objs "$OUT/focus_ui.o" "$OUT/focus_model.o" "$OUT/focus_ui_test.o" -lm \
    -o "$OUT/focus_ui_test.exe" || exit 1

echo "==> 运行"
( cd "$OUT" && ./focus_ui_test.exe ) || exit 1

if [ "$MAKE_PNG" = "1" ]; then
    if ! command -v convert >/dev/null 2>&1; then
        echo "需要 ImageMagick 的 convert 才能转 PNG" >&2
        exit 1
    fi
    for p in "$OUT"/*.ppm; do
        convert "$p" "${p%.ppm}.png" || exit 1
    done
    echo "PNG 已生成在 $OUT"
fi

echo "PPM 预览：$OUT"
