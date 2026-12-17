# 专注计时器 Pro · 工程源码

基于 **SiFli SDK v2.5.1 / LVGL v9 / sf32lb52-lchspi-ulp**，面向 390 × 450 屏幕的专注计时器固件。

```
src/focus/       产品代码（状态机、时间账本、双扇区存储、提示音线程、界面、上板自检）
src/main.c       入口：初始化 LVGL → focus_boot() → lv_timer_handler 循环
src/SConscript   只编译 src/*.c 与 src/focus/*.c
tests/           主机测试（纯逻辑/存储/界面渲染）、交叉编译与上板脚本
project/         SDK 工程配置（proj.conf、rtconfig.py、Kconfig）
```

## 编译与测试

```bash
cd peripheral_lab/tests
./run_host_tests.sh          # 主机：状态机 192 + 存储 256 断言
./run_focus_ui.sh            # 主机：界面 13 张渲染快照
./build_board.sh             # 交叉编译（需 SDK，输出 project/build_*/main.bin）
```

上板脚本：`board_run.py`（RTS 复位 + 串口命令）、`t17_measure.py`（T-17 计时精度读数）。

## 文档

产品需求、实验方案、测试报告、研制总结、板端验证记录都在仓库根目录 `docs/`。
