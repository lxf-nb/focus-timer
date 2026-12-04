# 研究报告选题与实施计划：按键抖动的实测与去抖参数取舍

> 对应作业题号：**12（按键抖动，第五章）**　基线工程：`code/ch05-io` 或本仓库 `peripheral_lab`
> 结论层级：只有「编译」和「上板」两级，不涉及 host / 桌面联网。

## 0. 为什么选这道题

| 判断维度 | 本题情况 |
| --- | --- |
| 外部依赖 | 只需要板子和一根 USB 线，不需要手机、路由器、云端服务器 |
| 变量可控 | 只有「去抖时间」一个自变量，其余（同一块板、同一个键、同一个人）都能锁住 |
| 数据形态 | 每次按压都产生一组边沿时间戳，天然是分布，能出直方图 / CDF / 箱线图 |
| 机制深度 | 能一路讲到触点弹跳的物理过程、ISR → 线程的上下文、采样相位、SDK 的 1 ms×20 实现 |
| 失败也有结论 | 若实测抖动只有 0.5 ms，结论就变成「20 ms 去抖过于保守」，同样是有效结论 |
| 工作量 | 约 150 行测量代码 + 170 次按压 + 半天分析 |

**不建议**选 18（对话耗时）、14（抖动缓冲）：两者都要先把第十一章跑通，还要拉上手机、服务器和网络，
网络抖动本身随时间变化，很难做到「一次只改一个量」。13（屏幕刷新）也不错，但对 UI 负载的设计要求更高，
留作备选（见第 12 节）。

## 1. 开题一页纸（可直接誊到报告第 1、2 节）

- **问题**：黄山派 KEY2 的机械抖动实际持续多久？把去抖窗口从 20 ms 缩短到 5 ms，会换来多少响应延迟，
  又要付出多少误触发？
- **假设（可证伪）**：KEY2 单次按下/松开的抖动持续时间 p99 ≤ 5 ms；因此把去抖窗口从 20 ms 降到 5 ms 后，
  一次按压被识别成多次的比例仍低于 5%，而按键响应延迟中位数下降约 15 ms（即两个窗口之差）。
  - 若实测 p99 > 5 ms，或 5 ms 下误触发率 > 5%，假设被否定——按作业规则不扣分，但要解释机制。
- **自变量**：去抖窗口 D（ms），取值 0 / 2 / 5 / 10 / 20。
- **因变量**：
  1. 抖动持续时长 `T_bounce = 最后一个边沿 − 第一个边沿`（µs），分「按下」「松开」两组；
  2. 误触发率 = 一次物理按压内被确认 ≥ 2 次的比例；
  3. 响应延迟 `L = t_confirm − t_first_edge`（µs）。
- **控制**：同一块板、同一个键（KEY2 / PA43）、同一个人、同一坐姿、每次按压间隔 2 s、系统停在首页不跑
  音频和网络业务；每个条件 ≥ 20 次，重复 3 轮。
- **测量方法**：GPIO 双边沿中断 + DWT 周期计数器打时间戳，中断里只写 RAM 数组，静默 50 ms 后在
  线程里统一打印。
- **风险**：DWT 在黄山派上是否可用；按键上是否有 RC 滤波把抖动削短；人工按压不可重复。
- **所用阶段**：`code/ch05-io`（若尚未拿到 `code/` 目录，用本仓库 `peripheral_lab`，改法相同，
  报告里明确写出基线）。

## 2. 时间定义（先把这三个时刻说清楚，否则数据没法解释）

```
电平  ──┐ ┌┐ ┌─┐ ┌─────────────          一次「按下」动作
        └─┘└─┘ └┘
        t_first   t_last
        |<-- T_bounce -->|
        |<-------- L = (t_last + D) − t_first ------->|
                                      t_confirm（连续 D 稳定）
```

- 一次物理「按下」产生 **一个** 抖动簇（burst）；「松开」再产生一个。两者分开统计。
- 若去抖策略是「边沿后必须稳定 D 才确认」（SDK 的 1 ms×20 就是这种，边沿会重置计数），则
  **`L ≈ T_bounce + D + 采样相位`**，而不是 `D`。这一点是本题分析的核心，很多报告会在这里写错。
- 若策略是「从第一个边沿起固定等 D 再读电平」，则 `L ≈ D`，但 D < T_bounce 时会在抖动中途误判。
  本实验固定用前一种（与 SDK 一致），并在报告里说明为什么。

## 3. 工程准备

1. 拿到 `code/` 目录后先确认基线能编译：
   ```sh
   tools/build_all.sh ch05-io          # 退出码必须为 0
   ```
2. 记录基线版本：串口启动日志第一行、`pb_version`、`git rev-parse --short HEAD`。
3. 新建**一个**文件放测量代码，不改业务逻辑：
   - 本仓库：`src/lab_key_probe.c`（`src/SConscript` 用 `Glob('*.c')`，自动进构建）
   - `code/ch05-io`：同样放 `src/`，若其 `SConscript` 是显式文件列表，则把文件名加进 `SRC_FILES`。
4. 所有改动处用 `/* [report] ... */` 标注，最后用 `tools/diff_stage.sh` 或 `diff -u` 出差异文件。

## 4. 第一步：先验证计时手段（30 分钟，不可跳过）

DWT 是 Cortex-M 内核自带的周期计数器，SDK 在 `drivers/include/bf0_hal_hlp.h` 里提供了
`HAL_DBG_DWT_Init()` / `HAL_DBG_DWT_GetCycles()`，计数频率用
`HAL_RCC_GetHCLKFreq(CORE_ID_DEFAULT)` 取。

```c
/* [report] DWT 自检：对已知 10 ms 延时取前后两次计数 */
HAL_DBG_DWT_Init();
uint32_t t0 = HAL_DBG_DWT_GetCycles();
rt_thread_mdelay(10);
uint32_t dt = HAL_DBG_DWT_GetCycles() - t0;
uint32_t us = (uint32_t)((uint64_t)dt * 1000000ULL / HAL_RCC_GetHCLKFreq(CORE_ID_DEFAULT));
rt_kprintf("[kp] check: %u cycles, %u us, hclk=%u Hz\r\n", dt, us, HAL_RCC_GetHCLKFreq(CORE_ID_DEFAULT));
```

判定：连续 10 次结果应落在 **9.0–11.5 ms**（`mdelay` 以 1 ms 节拍为单位，含调度抖动）。
若明显偏离（例如 100 倍），说明 HCLK 取错核心或 DWT 未使能，改用硬件定时器并写明分辨率。
**把这张 10 行的小表放进报告的「实验设计」里**，它证明你的尺子是准的。

## 5. 第二步：写测量模块（约 150 行）

### 5.1 中断：只写时间戳

```c
/* [report] 双边沿中断：只记录时间戳，绝不打印、不 malloc */
#define KEY2_PIN     43
#define EDGE_MAX     256

static volatile uint32_t s_edge[EDGE_MAX];
static volatile uint16_t s_edge_n;
static volatile uint32_t s_last_cyc;
static volatile uint8_t  s_active;
static volatile uint32_t s_ovf;

static void key_isr(void *arg)
{
    uint32_t t = HAL_DBG_DWT_GetCycles();
    if (!s_active) { s_active = 1; s_edge_n = 0; }
    if (s_edge_n < EDGE_MAX) s_edge[s_edge_n++] = t; else s_ovf++;
    s_last_cyc = t;
}
```

### 5.2 线程：静默 50 ms 后结算一个 burst

```c
/* [report] burst 结束判定：最后一次边沿之后静默 50 ms */
if (s_active && cyc_to_us(HAL_DBG_DWT_GetCycles() - s_last_cyc) > 50000) {
    rt_base_t level = rt_hw_interrupt_disable();      /* 快照时关中断，避免 ISR 改写 */
    uint16_t n = s_edge_n;
    uint32_t t0 = s_edge[0], t1 = s_edge[n - 1];
    rt_hw_interrupt_enable(level);
    int lv = rt_pin_read(KEY2_PIN);                   /* 静默后的稳定电平：1=按下，0=松开 */
    rt_kprintf("[kp] kind=%s edges=%u bounce_us=%u ovf=%u\r\n",
               lv ? "press" : "release", n,
               cyc_to_us(t1 - t0), s_ovf);
    s_active = 0; s_ovf = 0;
}
```

### 5.3 初始化与 msh 命令

```c
/* [report] 初始化：沿用 BSP 的 PA43 配置，不重新设上下拉 */
HAL_PIN_Set(PAD_PA43, GPIO_A43, PIN_NOPULL, 1);
rt_pin_mode(KEY2_PIN, PIN_MODE_INPUT);
rt_pin_attach_irq(KEY2_PIN, PIN_IRQ_MODE_RISING_FALLING, key_isr, RT_NULL);
rt_pin_irq_enable(KEY2_PIN, PIN_IRQ_ENABLE);

MSH_CMD_EXPORT(kp, key bounce probe);   /* kp start 30 / kp stop / kp check */
```

注意点：
- `rt_pin_attach_irq` 必须先于 `rt_pin_irq_enable`，否则驱动返回 `RT_ENOSYS`（见
  `drv_gpio.c` 的 `sifli_pin_irq_enable`）。
- `PIN_IRQ_MODE_RISING_FALLING` 会把该引脚重配为 `GPIO_NOPULL`，与 BSP 对 PA43 的配置一致，不会破坏按键电平。
- DWT 是 32 位计数器，240 MHz 下约 17.9 s 回绕一次；用无符号减法，且 burst 间隔远小于回绕周期，安全。
- `EDGE_MAX = 256` 足够；必须统计 `ovf`，溢出说明中断被长时间屏蔽，要在报告里说明。

## 6. 第三步：实验一 —— 抖动本身有多长（上板）

```text
kp start 30        # 收集 30 个 burst（约 15 次按下 + 15 次松开）
（每次按下保持约 0.3 s，间隔 2 s，用手机秒表或节拍器控制节奏）
```

- 每轮 30 次按压，共 3 轮，同一个人、同一坐姿、指尖按在键帽中心。
- 日志用 `tools/monitor.sh COMx` 保存，命名 `raw_bounce_r1.log` … `r3.log`。
- 期望每行形如：`[kp] kind=press edges=7 bounce_us=4213 ovf=0`。

数据要给出的量：`n`、中位数、p90、p99、最大值，按下与松开分开。若最大值远大于中位数（长尾），
要在报告里讨论「偶尔一次按得很慢/很斜」。

## 7. 第四步：实验二 —— 去抖时间换延迟（上板 + 离线回放）

### 7.1 上板抽验（必须做，作为「上板」层级证据）

把去抖状态机做成**运行时参数**，一次烧录即可切换条件，避免反复编译引入差异：

```text
kp debounce 5 20    # D=5 ms，连续测 20 次按压，打印 confirmed 次数与每次 L
kp debounce 20 20   # D=20 ms
```

状态机按 SDK 的语义实现：每 1 ms 采样一次，电平变化则计数重置为 D，计数归零即确认。
输出每次按压的 `confirmed`（1 次或多次）与 `L_us`。

每组 20 次 × 2 轮，D=5 与 D=20 交替做（r1: 5→20，r2: 20→5），抵消手感漂移。

### 7.2 离线回放（推荐，用来画出整条曲线）

原始边沿时间戳已经把信号完整记录下来了——数字引脚每次边沿都翻转电平，所以可以**离线重放**
任意 D 的去抖过程，得到 `误触发率 vs D` 与 `延迟 vs D` 的连续曲线。

- 优点：同一批按压数据在不同 D 下对比，是配对设计，消除了「这次按得重、那次按得轻」的方差。
- 必须在报告里标清楚：**抖动数据来自上板；D 曲线的其余点由离线回放得到；再用 D=5/20 两个上板点校验回放模型**
  （若两者 L 相差 > 2 ms 或误触发次数不一致，说明采样相位或线程调度建模不准，要如实写出并解释）。

## 8. 第五步：数据处理

纯标准库即可（本机没有 numpy / matplotlib）：

```python
import re, statistics
rows = []
for line in open("raw_bounce_r1.log", encoding="utf-8", errors="ignore"):
    m = re.search(r"kind=(\w+) edges=(\d+) bounce_us=(\d+)", line)
    if m:
        rows.append((m.group(1), int(m.group(2)), int(m.group(3))))

for kind in ("press", "release"):
    v = sorted(b for k, _, b in rows if k == kind)
    if not v: continue
    p = lambda q: v[min(len(v) - 1, int(q * len(v)))]
    print(kind, "n=%d p50=%d p90=%d p99=%d max=%d" % (len(v), p(.5), p(.9), p(.99), v[-1]))
```

要产出的图表：

| 编号 | 内容 | 说明 |
| --- | --- | --- |
| 图 1 | 一次按压的电平重建图 | 用边沿时间戳画阶梯波，横轴 µs，标出 `T_bounce` |
| 图 2 | `T_bounce` 直方图 + CDF（按下/松开两条） | 横轴 µs，纵轴次数/累计比例，标 p50/p99 |
| 图 3 | 误触发率 vs D | 离线曲线 + 两个上板校验点（带误差棒） |
| 图 4 | 响应延迟 vs D | 实测箱线图 + 模型线 `L = T_bounce + D` |
| 表 1 | 各 D 的 n / 中位数 / p99 / 误触发率 / 延迟 | 每个数字都能在日志里找到 |
| 表 2 | 复现命令与期望输出片段 | 给助教照做 |

## 9. 第六步：分析怎么写（这是拿分的地方）

1. **先回答假设成立与否**，用一句话 + 图 2 的 p99 数字。
2. **解释为什么 L 不是 D**：边沿不断重置去抖计数，所以延迟 = 抖动时长 + 窗口 + 采样相位。
   用图 4 的实测点与 `L = T_bounce + D` 直线对比；若实测系统性偏高 1–2 ms，指向 1 ms 采样相位与
   timer 线程调度。
3. **解释误触发曲线的拐点**：当 D 小于抖动的 p99 时，抖动中的某次弹跳会被当成第二次按下；
   拐点应出现在 `D ≈ p99(T_bounce)` 附近。若拐点明显偏左/偏右，讨论原因（长尾、按下与松开抖动不同）。
4. **联系课程内容**：SDK 的 `button.c` 用 1 ms 采样、20 次计数、软定时器在 timer 线程（优先级 4）里回调；
   本实验的 L 里就包含这段调度开销。可以引用第四章「回调只投递、线程做业务」的原则。
5. **给出工程建议**：如果 p99 只有 1–2 ms，20 ms 去抖换来的是 20 ms 白等；建议 5–8 ms，
   并说明为什么长按/双击判定仍要保留更长窗口（那是另一层逻辑，不与去抖混为一谈）。

## 10. 报告七节（3–6 页）逐节要点

| 节 | 篇幅 | 必须出现的东西 |
| --- | --- | --- |
| 1 问题与假设 | 0.5 页 | 一句话问题 + 带数字的可证伪假设 + 否定条件 |
| 2 实验设计 | 0.8 页 | 变量表、时间定义图、样本量、DWT 自检表、误差估计 |
| 3 实现 | 0.8 页 | 改的文件、关键 20 行、`[report]` 标记说明、为什么不动业务代码 |
| 4 结果 | 1.5 页 | 图 1–4、表 1–2，坐标轴带单位与样本数 |
| 5 分析 | 1 页 | 假设判定 → 机制 → 反例 → 工程建议 |
| 6 局限 | 0.4 页 | 一块板、一个人、一个键；按压姿态不可控；只测了数字引脚上的抖动，不含 RC 滤波前的波形 |
| 7 复现 | 0.6 页 | 基线 commit、编译命令、烧录、msh 命令、期望输出、日志文件名 |

## 11. 提交清单

- [ ] 报告 PDF/Markdown，七节齐全
- [ ] 差异文件（`tools/diff_stage.sh` 或 `diff -u`）
- [ ] 原始串口日志：`raw_bounce_r1..r3.log`、`debounce_d5_r1.log`、`debounce_d20_r1.log`（未编辑）
- [ ] 复现说明：从哪个阶段、什么命令、应该看到什么
- [ ] 每个结论标层级：**编译** / **上板**；离线回放的部分明确写「基于上板数据的离线回放」
- [ ] 自查：所有数字能在日志里找到；每个条件 ≥ 3 次重复；给了最大值或 p99，不只给平均值

## 12. 时间安排与备选

| 天 | 任务 |
| --- | --- |
| D1 上午 | 编译基线、DWT 自检、跑通 `kp start` 打印 |
| D1 下午 | 实验一 3 轮采集（约 90 次按压） |
| D2 上午 | 实现参数化去抖，D=5/20 各 2 轮上板 |
| D2 下午 | 离线回放脚本 + 4 张图 |
| D3 | 写报告 1–5 节 |
| D4 | 局限/复现、差异文件、自查、留缓冲 |

**备选题目**（若按键不可用，或不想按 170 次）：
- 题 11（电池 ADC 采样质量）：改动更小，能全自动跑，但噪声可能只有几个 LSB，结论容易平淡；
- 题 13（LVGL 缓冲与帧率）：需要先设计一个固定负载的动画页面，再改绘制缓冲大小，
  分析里可以讲清「渲染时间 vs DMA 传输时间」的重叠，深度也不错。

## 13. 加分点线索（可选）

本仓库 `src/modules/test_key.c` 的去抖是「20 ms 轮询 + 连续 3 次一致」，实际确认窗口约 **60 ms**，
而教程第五章的 SDK `button` 库是 **1 ms × 20 = 20 ms**。两者都叫「去抖」，代价差 3 倍。
如果你在报告里用实测数据指出这个差异，并给出复现步骤与修改建议，属于作业里的加分项（最多 +5）。
