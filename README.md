# Focus Timer — 嵌入式专注计时器

SiFli SF32LB52 开发板上的专注计时器（番茄钟）。期末大作业项目，题库 P01。

**一句话**：在一块没有电池、没有文件系统、单核 RTOS 的板子上，做一个
时间可信、断电不丢记录的计时产品。

```bash
git clone https://github.com/lxf-nb/focus-timer.git
cd focus-timer/peripheral_lab/tests && ./run_host_tests.sh
```

当前版本：`v1.0.1`（交叉编译通过；主机测试 448 项 + 界面渲染 13 张（含记录页）通过；focus 模块 text 10.8 KB / bss 8.5 KB；**L4 12 条、L5 2 条板端均已跑**——T-07 注入、T-17 打点读数为实测，其余为作者口述通过；T-17 读数见 `docs/evidence/L5-T17-accuracy.txt`）。

## 这个项目要回答的三个问题

| 问题 | 做法 | 证据 |
| --- | --- | --- |
| 计时准不准 | 绝对时间账本，不做 `remaining -= 100` 的增量记账 | 独立时钟对比 25 分钟，偏差 ≤ ±3 秒 |
| 断电会怎样 | 双扇区快照 + header 最后写，header 就是提交点 | 对写入流程每个字节位置注入断电，113 个位置零异常 |
| 播声音卡不卡 | 提示音独立线程，UI 线程只发请求不等结果 | 到时提示音期间界面持续响应触摸 |

## 快速开始

### 只跑逻辑（不需要开发板、不需要 SDK）

```bash
cd peripheral_lab/tests
./run_host_tests.sh
```

Windows 下用 MinGW：

```bash
CC=/d/vscode/mingw/mingw64/bin/gcc.exe ./run_host_tests.sh
```

预期输出：`focus_model_test` 192 项检查、`focus_store_test` 256 项检查，全部通过。

### 检查板端源文件能不能编过（不需要交叉工具链）

```bash
cd peripheral_lab/tests
SDK=/d/SiFli-SDK/v2.5.1 ./check_board_sources.sh
```

用 `tests/sdk_stub/` 里的签名级替身头文件（对照 SDK 真实声明抄写）做
`-Wall -Wextra -Werror` 的语法与类型检查，LVGL 用 SDK 里的真头文件。
这**不替代交叉编译**，但能在 SDK 环境装好之前抓出「忘了 include」
「参数类型不对」这类错误——它已经抓出过 3 个真实的编译错误。

### 在电脑上看界面长什么样（不需要开发板）

```bash
cd peripheral_lab/tests
./run_focus_ui.sh          # 输出 PPM 到 build_host/focus_ui/
./run_focus_ui.sh --png    # 需要 ImageMagick，转成 PNG
```

用 `src/focus/focus_ui.c` **本体**加 SDK 里真实的 LVGL v9 源码，在主机上
把每种状态渲染成图片，并断言没有控件跑出 390×450 边界。改完布局先跑这个，
比烧板子快得多。

它已经抓到过两个真实缺陷：`DONE` 状态没有重播提示音的入口（`focus_app_replay_chime()`
写了但没接上），以及副标题里的 `·`（U+00B7）在 Montserrat 字体里没有字形、
显示成方块。**这类问题交叉编译和主机逻辑测试都发现不了，只有真渲染才看得见。**

### 编译固件（需要 SiFli SDK v2.5.1）

```bash
# 1. 设置 SDK 环境（每开一个新终端都要做）
D:\SiFli-SDK\v2.5.1\set_env.bat gcc

# 2. 编译
cd peripheral_lab/project
scons --board=sf32lb52-lchspi-ulp -j8
```

产物在 `project/build_sf32lb52-lchspi-ulp_hcpu/`（`main.bin` 1.5 MB、`main.elf` 14 MB）。

**推荐用一键脚本**，它已经处理了两个必踩的坑：

```bash
cd peripheral_lab/tests
./build_board.sh          # 增量编译
./build_board.sh clean    # 先 clean 再编
```

手动编译的两个坑（`build_board.sh` 已处理）：

| 现象 | 原因 | 解法 |
| --- | --- | --- |
| `Malformed utf-8 in 'build_*/Kconfig'` | SDK 的 `building.py:3143` 用 `open(...,'w')` 写 Kconfig 不指定编码，Windows 默认 GBK；kconfiglib 按 UTF-8 读。工作区路径含中文就必炸 | `export PYTHONUTF8=1` |
| `sdk_env.py: error: unrecognized arguments: clean` | `source export.sh` 时 `"$@"` 继承调用脚本的位置参数 | source 前 `set --` 清空，之后恢复 |
| `Bash/Service/CreateInstance/... HCS_E_SERVICE_NOT_AVAILABLE` | PowerShell 里的 `bash` 指向 WSL 默认发行版（本机是 `docker-desktop`），它没启动就报这个 | 用 Git 自带的 MSYS bash 跑：`& 'D:\git\Git\bin\bash.exe' peripheral_lab/tests/build_board.sh` |

**烧录**：使用 SDK/CodeKit 生成的完整下载配置（含 bootloader、分区表、应用），
不要只写单个 bin 到猜测的地址。

## 代码结构

```
peripheral_lab/src/focus/
  focus_model.h/.c        状态机 + 时间账本（纯 C，无 RTOS/LVGL 依赖）
  focus_store.h/.c        双扇区快照存储（纯 C，flash 通过后端注入）
  focus_store_flash.h/.c  存储的板端后端（rt_flash_* → FS_REGION）
  focus_chime.h/.c        提示音线程（16 kHz PCM，可中途取消）
  focus_app.h/.c          粘合层：工作线程、落盘、快照
  focus_ui.h/.c           LVGL 界面（只在 UI 线程调用）
  focus_main.c            启动入口

peripheral_lab/tests/
  focus_model_test.c      状态机穷举 45 组 + 时间账本 + 格式化
  focus_store_test.c      断电注入 + 环形覆盖 + CRC + 跨日汇总
  focus_ui_test.c         主机渲染 13 张（含记录页）+ 越界断言
  run_host_tests.sh       一条命令跑完上面两个逻辑测试
  run_focus_ui.sh         主机渲染界面，输出 PPM 预览
  check_board_sources.sh  板端源文件的语法/类型检查（用 sdk_stub）
  build_board.sh          一键交叉编译（自动处理中文路径 + 参数隔离）
  sdk_stub/               RT-Thread / audio_server / drv_flash 的签名级替身
```

### 依赖方向（不许反向）

```
focus_ui  →  focus_app  →  focus_model
                     ↘   focus_store  →  focus_store_flash
                     ↘   focus_chime
```

`focus_model` 和 `focus_store` 不 include 任何 RTOS / LVGL 头文件，
这是它们能在 PC 上编译并穷举测试的前提。

## 设计要点

### 时间账本

```c
remaining_ms = planned_ms - (accum_ms + (now_ms - start_ms));
```

- 暂停时 `accum_ms += now - start_ms`，继续时 `start_ms = now`
- `now_ms` 由调用方注入，模型自己不看时钟 → 测试里可以任意跳跃时间
- 无符号减法天然处理 `rt_tick` 在 49.7 天处的回绕

### 存储

每个扇区 4 KB，只用前 528 字节：

| 偏移 | 内容 |
| --- | --- |
| 0 | header 16 B：magic / version / count / gen / crc32 |
| 16 | 记录区，最多 32 条 × 16 B |

写入顺序：**擦目标扇区 → 写记录 → 最后写 header**。
header 是提交点，它没写完就等于这次写入没发生。

`gen`（提交代号）每次落盘 +1，单调递增。不能用「第一条记录的 seq」
做版本比较——环形覆盖后它会回退，这个 bug 是被断电注入测试抓出来的。

### 线程

| 线程 | 优先级 | 栈 | 职责 |
| --- | --- | --- | --- |
| UI（LVGL） | 19 | — | 只操作 LVGL 对象，命令走非阻塞接口 |
| focus | 20 | 3072 B | 推进时间、判定到时、落盘 |
| chime | 18 | 4096 B | 送 PCM，播完就睡 |

优先级数字越小越高。chime 比 UI 高，所以它必须主动 `mdelay` 让出，
不能忙等。落盘在 focus 线程做，因为擦 flash 会关中断几毫秒。

## 文档

- [产品需求规格](docs/产品需求规格-专注计时器Pro.md) — 14 条必达需求 + 非功能指标（拓展项明确不做）
- [实验方案](docs/实验方案-专注计时器Pro.md) — 架构、数据流、状态机、预研、测试、六周排期
- [测试报告](docs/测试报告-专注计时器Pro.md) — 40 条用例的分层结果、缺陷记录、已知限制
- [研制总结](docs/研制总结-专注计时器Pro.md) — 三个技术决策的取舍、没做成的部分、个人贡献
- [开发日志](docs/开发日志-专注计时器Pro.md) — 按日记录决策、问题、验证与关联提交
- [选题对比](docs/选题对比与推荐.md) — 五个方向的评分与取舍
- [L4 执行清单](docs/L4-执行清单.md) — 上板后逐条勾选的 12 条用例（含命令、期望输出、取证）
- [L5 执行清单](docs/L5-执行清单.md) — 计时准确性 T-17 与暂停连点 T-05 的勾选表
- [交付清单](docs/交付清单.md) — 归档索引：源码/Git 历史、固件 sha256、依赖与构建、证据位置
- [答辩脚本](docs/答辩脚本.md) — 现场演示顺序、关键代码讲解、追问清单

## 上板预研（W1 必做，三个未知数）

固件里已经内置两条 finsh 命令，上板后串口敲即可：

```
preflight_flash              # P2：FS_REGION 能不能擦写（决定存储路线）
focus_selftest chime         # P3：提示音正常播
focus_selftest rtc           # P1：RTC 读通路与走时
focus_selftest store         # 落盘通路与今日汇总
```

每项的判据、失败预案、要记录的数据都写在对应的记录模板里：

- [P2 · FS_REGION 可擦写性](docs/preflight-flash.md) — **先做这个**，它最可能推翻设计
- [P1 · RTC 断电保持](docs/preflight-rtc.md) — 决定记录要不要带时间戳
- [P3 · 音频通路与阻塞行为](docs/preflight-audio.md) — 决定提示音会不会卡 UI

## 已知限制

- **断电续计不支持**：板子没有电池，RTC 备份域能否保持未实测（预研 P1）。
  断电后重开只能看到历史记录，看不到「刚才那个会话还剩多久」。
- **无中文界面**：SDK 只带 Montserrat 字体，没有中文字库。
- **归日按 UTC**：不引入时区表，跨日汇总以 UTC 0 点为界。
- **验证台禁用休眠**：`CONFIG_BSP_USING_PM` 未启用，不宣称低功耗。

## 许可

课程作业，仅供学习参考。
