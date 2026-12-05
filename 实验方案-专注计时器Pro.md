# 实验方案：专注计时器 Pro（方向 B / 题库 P01）

> 配套文档：《产品需求规格-专注计时器Pro.md》（需求编号 R-xx / X-xx / N-xx 在本文件中直接引用）
> 本文回答四件事：**系统怎么搭、时间怎么保证准、记录怎么保证不丢、怎么证明这两件事做到了。**
> 平台：黄山派 SF32LB52（`sf32lb52-lchspi-ulp`）、SiFli SDK v2.5.1、RT-Thread、LVGL v9、390×450 AMOLED
> 代码基线：`peripheral_lab`

---

## 0. 这个项目的技术核心是什么（先说结论，避免做成"演示界面"）

功能只有五个状态、四个按钮，**一周就能做出能跑的版本**。真正决定成绩的不是功能，是下面三个问题：

| # | 问题 | 为什么它值钱 | 本项目怎么答 |
| --- | --- | --- | --- |
| 1 | 你怎么证明这个钟是准的？ | 计时器最容易被问倒的一句：「你拿什么对过？」 | 用**两个独立时基**互相校验（系统 tick vs RTC），再用手机秒表做第三方，给出 5 次 25 分钟实测偏差 |
| 2 | 写记录时拔电会怎样？ | 手册 7.2 明确要求测「时间异常」；这类问题最能区分"能跑"和"能交付" | 双扇区快照 + 提交头，**主机侧在每个写入字节位置注入断电**，证明永远能恢复到旧快照或新快照 |
| 3 | 界面会不会因为播提示音卡住？ | 手册反复强调 UI 线程只做 UI | 提示音在独立线程，单槽待播 + 会话号取消，UI 线程从不等待 |

**答辩时的主线叙事**：这不是一个番茄钟 App 的移植，而是「在无电池、无文件系统、单核 RTOS 的板子上，如何做出一个时间可信、数据不丢的计时产品」。

---

## 1. 产品闭环（一句话验收）

> 上电 → 选 25 分钟 → 开始 → 秒数递减 → 暂停停住 → 继续接着走 → 到时响三声 → 确认 → 首页显示「今天 1 次 / 25 分钟」→ 拔电重上电 → 记录还在。

这条链路**必须能在单块开发板上、不接任何外设的情况下跑通**。任何一步需要外接模块，都算方案有问题。

---

## 2. 系统设计

### 2.1 系统架构图（交付图 1）

```mermaid
graph TB
    subgraph APP["应用层（本项目新写）"]
        MODEL["focus_model.c<br/>纯 C 状态机 + 时间账本<br/>无 RTOS/LVGL 依赖"]
        APP["focus_app.c<br/>工作线程 · 快照发布 · 编排"]
        UI["focus_ui.c<br/>LVGL v9 页面与手势"]
        CHIME["focus_chime.c<br/>提示音播放线程"]
        STORE["focus_store.c<br/>记录环形存储 + 后端接口"]
    end

    subgraph BASE["基线层（peripheral_lab 已有，复用不改语义）"]
        LABUI["lab_ui.c<br/>边缘手势 / 卡片 / 详情页"]
        LABSND["lab_game_sound.c<br/>单槽待播 + 会话号取消<br/>（仅作为写法参考）"]
        LABAUD["lab_audio.c<br/>audio_server 打开/写/关闭"]
        LABIO["lab.c<br/>state_lock + 快照发布"]
    end

    subgraph SYS["系统层（SDK / RT-Thread）"]
        TICK["rt_tick_get()<br/>1000 Hz 单调时基"]
        RTC["rt_device rtc<br/>独立时基（打时间戳）"]
        FLSH["NOR flash 扇区<br/>erase 4 KB / 按字节写"]
        AUD["audio_server<br/>AUDIO_TYPE_LOCAL_MUSIC"]
        LV["LVGL v9 + littlevgl2rtt"]
        TOUCH["触摸输入"]
    end

    UI -->|"用户意图：START/PAUSE/STOP/SET<br/>（只发命令，不改状态）"| APP
    APP -->|"调用纯函数，返回新状态"| MODEL
    APP -->|"lab_publish 式快照<br/>status + revision + remaining_ms"| UI
    APP -->|"到时触发一次"| CHIME
    APP -->|"会话结束：追加一条记录"| STORE
    CHIME --> LABAUD
    CHIME -->|"播放失败 → 静音本次，不改结果"| APP
    STORE -->|"erase / program / read"| FLSH
    MODEL -->|"now_ms = rt_tick_get()"| TICK
    APP -->|"读一次日历，写记录时间戳"| RTC
    UI --> LV
    UI --> TOUCH
    UI -.->|"复用"| LABUI
    APP -.->|"复用锁与快照范式"| LABIO
```

**关键接口（写清楚才叫架构图，不是框图）**

| 生产者 | 消费者 | 数据 | 格式 / 单位 | 更新周期 | 同步方式 |
| --- | --- | --- | --- | --- | --- |
| `focus_ui` | `focus_app` | 用户命令 | `enum {CMD_START, CMD_PAUSE, CMD_RESUME, CMD_STOP, CMD_CONFIRM, CMD_SET_MIN}` + `uint8_t minutes` | 事件驱动 | 直接调用（命令处理 O(1)，不含 I/O） |
| `focus_app` | `focus_ui` | 状态快照 | `focus_snapshot_t {state, revision, remaining_ms, planned_s, today_count, today_min}` | 100 ms 或被命令触发 | 互斥锁内整份复制（沿用 `lab_snapshot` 范式） |
| `focus_app` | `focus_chime` | 播放请求 | `uint8_t pattern`（0=三声短，1=一声长） | 每次到时 1 次 | 单槽待播 + generation 号 |
| `focus_app` | `focus_store` | 记录 | `focus_rec_t`（20 B，见 §4.2） | 每次会话结束 1 次 | 同步调用（在工作线程内，不在 UI 线程） |
| `focus_store` | flash | 扇区快照 | 4 KB / 扇区，2 个扇区 | 每次记录 1 次 | 同步 |

**为什么 `focus_model.c` 不依赖 RT-Thread 和 LVGL**：这是全项目最重要的一条设计决策。它让状态机和时间账本可以在 PC 上用 gcc 编译、用 `assert` 跑 45 组状态迁移（5 状态 × 9 命令），而不需要上板。手册 7.1 说「主机单元测试适合状态机」——这条就是把那句话落到实处。

### 2.2 数据流图（交付图 2）

```mermaid
graph LR
    subgraph IN["输入"]
        BTN["触摸按钮<br/>（UI 线程）"]
        TICK["rt_tick_get()<br/>uint32 ms，单调"]
        RTCIN["rtc 设备<br/>time_t 秒"]
    end

    subgraph CORE["处理（工作线程，100 ms 唤醒）"]
        ACC["时间账本<br/>remaining_ms = planned_ms<br/>− (accum_ms + (now − start_tick))"]
        SM["状态机<br/>IDLE/RUNNING/PAUSED/DONE"]
        FMT["格式化 mm:ss<br/>向上取整"]
        REC["组装记录<br/>planned_s / actual_s / result / ts"]
    end

    subgraph OUT["输出"]
        SCR["AMOLED 390×450<br/>大号时间 + 状态色"]
        SPK["喇叭<br/>三声提示音"]
        FL["flash 双扇区快照"]
    end

    BTN -->|"命令 + 参数"| SM
    TICK -->|"now_ms"| ACC
    SM -->|"running / paused / start_tick"| ACC
    ACC -->|"remaining_ms"| FMT
    FMT -->|"字符串，仅 revision 变化时重绘"| SCR
    ACC -->|"remaining_ms == 0 上升沿"| SM
    SM -->|"进入 DONE，仅一次"| SPK
    SM -->|"进入 READY 前"| REC
    RTCIN -->|"ts（可能无效 → 记 0）"| REC
    REC -->|"20 B 记录"| FL
```

**图中每个箭头的数据边界都要能对上代码**，这是答辩时被追问「这个数据谁写的」时的依据。

### 2.3 状态机图（交付图 3）

```mermaid
stateDiagram-v2
    [*] --> READY

    READY --> RUNNING : START / 启动时基，remaining=planned
    RUNNING --> PAUSED : PAUSE / 累加已用，冻结显示
    PAUSED --> RUNNING : RESUME / 重设 start_tick
    RUNNING --> DONE : remaining 减到 0 / 响铃，只触发一次
    DONE --> READY : CONFIRM / 写记录，更新今日汇总
    RUNNING --> CONFIRM_ABORT : STOP / 弹确认
    PAUSED --> CONFIRM_ABORT : STOP / 弹确认
    CONFIRM_ABORT --> RUNNING : NO / 原节奏继续推进
    CONFIRM_ABORT --> PAUSED : NO / 保持暂停
    CONFIRM_ABORT --> READY : YES / 记一条 ABORT
    READY --> SETTING : SET
    SETTING --> READY : OK / 写回 planned
    READY --> LOG : LOG
    LOG --> READY : 返回手势
    DONE --> DONE : START（置灰，无效）
```

**必须能回答的四个边角问题**（手册 5.3 明确点名）：

| 问题 | 本项目的答案 |
| --- | --- |
| 连续点击开始会怎样？ | `RUNNING` 状态下 `START` 已变 `PAUSE`；即使误触，`focus_model_apply(CMD_START)` 在非 `READY` 状态返回 `-EBUSY` 且不改任何字段（T-11 覆盖） |
| 重复请求会怎样？ | 所有命令都是幂等的：对已 `PAUSED` 的会话再发 `PAUSE`，`accum_ms` 不变 |
| 到时后迟到的回调会怎样？ | 到时判定用「上一帧 remaining > 0 且本帧 == 0」的上升沿，且 `DONE` 状态不再接受到时事件；`chime` 用 generation 号，旧请求不会覆盖新请求 |
| 返回页面后会怎样？ | 模型在独立线程，页面销毁不影响；首页顶部显示 `RUNNING 12:34` 状态条（R-14） |

---

## 3. 时间账本：本项目的第一技术点

### 3.1 为什么不用「每帧减 100 ms」

错误写法（也是手册点名的风险「用 UI 刷新次数计时」）：

```c
/* 反例：不要这样写 */
void on_timer_100ms(void) { remaining_ms -= 100; if (remaining_ms == 0) done(); }
```

错在两点：
1. 定时器被高优先级任务挤占时会丢拍，误差**累积**；
2. 暂停/继续要额外维护一堆标志，容易出现「暂停时仍在减」的 bug。

### 3.2 正确写法：绝对时基 + 账本

```c
/* focus_model.c —— 纯 C，不 include rtthread.h，时间由调用方注入 */
typedef struct {
    focus_state_t state;
    uint32_t planned_ms;
    uint32_t accum_ms;      /* 已累计的运行时长（每次 PAUSE 时结算） */
    uint32_t start_ms;      /* 本段运行的起点；仅 RUNNING 有意义 */
    uint8_t  planned_min;
} focus_model_t;

static uint32_t model_elapsed(const focus_model_t *m, uint32_t now_ms)
{
    uint32_t e = m->accum_ms;
    if (m->state == ST_RUNNING) e += (uint32_t)(now_ms - m->start_ms); /* 无符号减法，天然处理回绕 */
    return e;
}

uint32_t focus_model_remaining_ms(const focus_model_t *m, uint32_t now_ms)
{
    uint32_t e = model_elapsed(m, now_ms);
    return (e >= m->planned_ms) ? 0u : (m->planned_ms - e);
}
```

**三个必须讲清楚的点**：

1. **误差不累积**。剩余时间是从 `start_ms` 一次算出来的绝对差，工作线程晚醒 300 ms，下一次算出来的值自动补回来。线程只负责「显示」和「发现到零」，不负责「记账」。
2. **无符号减法天然处理回绕**。`rt_tick_t` 在 1000 Hz 下 49.7 天回绕，`(uint32_t)(now - start)` 在回绕点仍然正确。
3. **暂停只需一次结算**：`PAUSE` 时 `accum_ms += now - start_ms`；`RESUME` 时 `start_ms = now`。没有第二套标志。

### 3.3 到时判定的上升沿

```c
/* 工作线程每 100 ms 跑一次；用 prev_remaining 做边沿检测 */
uint32_t now = (uint32_t)rt_tick_get();
uint32_t rem = focus_model_remaining_ms(&m, now);
if (prev_rem > 0 && rem == 0 && m.state == ST_RUNNING) {
    focus_model_apply(&m, CMD_TIMEUP, now);   /* → DONE，内部只接受一次 */
    focus_chime_play(CHIME_THREE_BEEPS);      /* 非阻塞，失败不改结果 */
}
prev_rem = rem;
```

**为什么要边沿而不是「`rem == 0` 就响」**：工作线程在 `DONE` 状态还会继续跑（要刷新界面），若用电平判定，每 100 ms 会再响一次。这是本项目最容易写出的 bug，T-10 专门覆盖。

### 3.4 工作线程的节奏

| 项 | 取值 | 理由 |
| --- | --- | --- |
| 线程名 / 栈 | `focus` / 3072 B | 只做算术 + 一次 `rt_snprintf` + 一次锁，无 I/O |
| 优先级 | 20（低于 UI 主线程 19） | 界面永远优先；模型算得慢一点不影响准确性（见 §3.2） |
| 唤醒周期 | 100 ms | 秒级显示只需 1 Hz；100 ms 留 10 倍余量，兼顾「到零」的响应 |
| 让出方式 | `rt_thread_mdelay(100)` | 不用忙等 |

**为什么 100 ms 而不是 1000 ms**：显示每秒变一次，但若工作线程 1000 ms 醒一次，唤醒时刻与真实秒边界可能差近 1 秒，用户会看到 `00:05` 停了 1.9 秒再跳到 `00:03`。100 ms 采样让显示抖动 ≤ 100 ms，肉眼不可见。

---

## 4. 记录存储：本项目的第二技术点

### 4.1 先确认硬件事实（预研 P2 要实测）

从 `peripheral_lab/project/build_sf32lb52-lchspi-ulp_hcpu/ptab.h` 读到的分区表：

| 分区 | 起始 | 大小 | 用途 |
| --- | --- | --- | --- |
| `FLASH_TABLE` | `0x12000000` | `0x8000` | 分区表本身 |
| `HCPU_FLASH_CODE` | `0x12020000` | `0x800000` | 应用代码 |
| `DFU_FLASH_CODE` | `0x12820000` | `0x60000` | DFU |
| `DFU_DOWNLOAD_REGION` | `0x12880000` | `0x120000` | DFU 下载区 |
| **`FS_REGION`** | **`0x129A0000`** | **`0x400000`（4 MB）** | 文件系统区，`main.map` 中出现 0 次 → **未被链接使用** |
| `KVDB_DFU_REGION` | `0x12DA0000` | `0x4000` | KVDB |
| `KVDB_BLE_REGION` | `0x12DA4000` | `0x4000` | KVDB |

而 `custom_mem_map.h` 的 `FAL_PART_TABLE` **只登记了 `dfu` 和 `ble` 两个分区**：

```c
#define FAL_PART_TABLE \
{ \
    {FAL_PART_MAGIC_WORD, "dfu", NOR_FLASH2_DEV_NAME, KVDB_DFU_REGION_OFFSET, KVDB_DFU_REGION_SIZE, 0}, \
    {FAL_PART_MAGIC_WORD, "ble", NOR_FLASH2_DEV_NAME, KVDB_BLE_REGION_OFFSET, KVDB_BLE_REGION_SIZE, 0}, \
}
```

**结论与风险**：`FS_REGION` 有 4 MB 空闲空间，但**没有登记进 FAL**；`custom_mem_map.h` 位于 `build_*/` 目录，是构建生成物，**手册 6.1 明确要求「配置改在人工维护文件，避免只修改构建目录内自动生成的头文件」**——所以不能直接改它。

**因此存储分两条路线，预研 P2 决定走哪条**：

| 路线 | 做法 | 优点 | 风险 |
| --- | --- | --- | --- |
| **A（首选，已核实可行）** | 直接用 BSP 的 `rt_flash_read/write/erase` 对 `FS_REGION_START_ADDR` 之后的一段做扇区读写，**不经过 FAL、不碰生成文件** | SDK 自带例程就是这么用的；不引入 FlashDB 依赖，代码量最小 | 需上板确认写保护状态（预研 P2） |
| **B（备选）** | 在项目里提供**自己维护的** `custom_mem_map.h`（SDK 允许工程覆盖），给 FAL 加第三分区，再用 `fal_blk_device_create` + 裸块读写 | 走标准路径，示例多 | 覆盖生成文件的做法本身要在文档里说明理由；FlashDB 会引入额外 RAM 与调试面 |

> **不用 FlashDB 的 KVDB 存记录的理由**：记录是定长、按序、定量的（32 条），用 KVDB 会把「环形覆盖」这件事交给库，反而看不清行为；而本项目恰恰要**证明**覆盖过程中掉电不坏。自己写 40 行更可控、更好测。

#### 4.1.1 已核实的 SDK 接口（路线 A 的落地依据）

在 `D:\SiFli-SDK\v2.5.1` 中查证到三处证据，路线 A 不需要任何猜测：

**① 接口声明**：`rtos/rtthread/bsp/sifli/drivers/drv_flash.h:58/67/77`

```c
int rt_flash_read(uint32_t addr, uint8_t *buf, int size);   /* 返回实际读到的字节数，0 = 失败 */
int rt_flash_write(uint32_t addr, const uint8_t *buf, int size); /* 返回实际写入字节数，0 = 失败 */
int rt_flash_erase(uint32_t addr, int size);                /* RT_EOK = 成功 */
#define SPI_NOR_SECT_SIZE (4096)                            /* drv_flash.h:18 */
```

**② 地址语义**：`drv_flash.h:52-57` 注释明确写「start address for flash memory」，且例程直接拿 `FS_REGION_START_ADDR` 当参数传进去 —— 说明这是**内存映射的绝对地址**（`0x129A0000`），不是设备内偏移。

**③ 官方例程就是这么用的**：`example/rt_device/nor_flash/src/main.c:16-17` 直接定义

```c
#define FLASH_RW_TEST_START_ADDR   (FS_REGION_START_ADDR)
#define FLASH_RW_TEST_LENGTH       (FS_REGION_SIZE)
```

然后 `rt_flash_erase(addr, total)` → `rt_flash_write(addr + i*4096, data, 4096)` → 直接 `memcmp` 内存映射地址读回（`main.c:112`）。**这证明 `FS_REGION` 可以被应用层直接擦写，不需要 FAL、不需要文件系统、不需要改生成头文件。**

**④ 对齐要求**（README 原文：「NOR FLASH的擦操作需要以4KB对齐（包括地址和长度），读写没有要求」）：
- 擦除：地址与长度都必须 4 KB 对齐 → 我们的两个扇区 `0x129A0000` 和 `0x129A1000` 天然对齐；
- 写入：无对齐要求，20 B 可直接写。

**⑤ 并发安全**：`rt_flash_lock/unlock` 由 `nor_lock/nor_unlock`（`drv_spi_flash.c:71-95`）在写擦路径内部调用，且会 `rt_hw_interrupt_disable()`。`rt_flash_write`/`rt_flash_erase` 内部已加锁（`drv_spi_flash.c:539/577`），**应用层不需要额外加锁**，但要知道写擦期间中断被关，单次 4 KB 擦除会带来毫秒级中断延迟 —— 这是不能放在 UI 线程的第二个理由（第一个是逻辑上的「UI 只做 UI」）。

**⑥ 写源缓冲区限制**（`drv_spi_flash.c:514-527` 注释与代码）：源缓冲区不能与目标在**同一片 flash**（XIP 冲突），也不能跨 1 MB 边界。代码里有 `IS_SAME_FLASH_ADDR(buf, addr)` 检测并自动 `malloc + memcpy` 中转 —— 我们的记录结构体在 RAM，天然满足，不会触发这条慢路径。

### 4.2 记录格式（20 字节定长）

```c
/* focus_store.h */
#define FOCUS_REC_MAGIC   0x46524331u   /* "FRC1" */
#define FOCUS_REC_SLOTS   32

typedef struct {
    uint32_t magic;        /* FOCUS_REC_MAGIC，用于识别有效槽 */
    uint32_t seq;          /* 全局单调序号，越大越新；环形覆盖时用它排序 */
    uint32_t ts;           /* Unix 秒；RTC 未设置时为 0 */
    uint16_t planned_s;    /* 计划时长，秒 */
    uint16_t actual_s;     /* 实际经过时长，秒 */
    uint8_t  result;       /* 0=DONE 1=ABORT */
    uint8_t  reserved;
    uint16_t crc16;        /* 前 18 字节的 CRC-16/CCITT-FALSE */
} focus_rec_t;             /* 20 B，4 字节对齐 */
```

32 条 × 20 B = **640 B**，一个 4 KB 扇区装得下，且留出余量。

### 4.3 双扇区快照：为什么这样就能防掉电

```
扇区 A (4 KB)                     扇区 B (4 KB)
┌──────────────────────┐          ┌──────────────────────┐
│ header: magic/seq/cnt │          │ header: magic/seq/cnt │
│         crc           │          │         crc           │
├──────────────────────┤          ├──────────────────────┤
│ rec[0] .. rec[31]     │          │ rec[0] .. rec[31]     │
│ (640 B, 每条自带 crc) │          │ (640 B, 每条自带 crc) │
└──────────────────────┘          └──────────────────────┘
        ↑ 当前有效                            ↑ 上次有效
```

**写入流程（顺序不可交换）**：

1. 读两个扇区的 header，选出 `seq` 较大且 `crc` 正确的那个作为**当前**，另一个作为**目标**。
2. `erase(目标扇区)`。
3. 把「当前快照的记录集 + 新记录」按新 `seq = cur.seq + 1` 写入目标扇区的**记录区**。
4. 最后写目标扇区的 **header**（含 `magic`、`seq`、`count`、`crc`）。

**为什么这样就安全**：

- 第 2 步之后、第 4 步之前断电 → 目标扇区 header 的 `magic` 是擦除态 `0xFF`，判为无效 → 回退到当前扇区，**数据是写入前的状态**。
- 第 4 步写到一半断电 → header 的 `crc` 对不上 → 同样判为无效 → 回退。
- 第 4 步写完 → 新快照生效。
- **任何时刻最多只有一个扇区是有效的**，且它一定是「完整的旧快照」或「完整的新快照」，不存在半条记录。

**代价（要主动说出来，这是加分点）**：每条记录 = 一次 4 KB 擦除。按每天 32 条算，一年 11680 次擦除；NOR flash 典型擦写寿命 10 万次 → **约 8.5 年**，远超课程周期。答辩被问「这样写会不会写坏 flash」，答案就是这道算术。

### 4.4 后端抽象（为了能在主机上注入断电）

```c
/* focus_store.h —— 存储后端，主机测试用 RAM 实现，板端用 flash 实现 */
typedef struct {
    int (*erase)(void *ctx, uint32_t sector_index);
    int (*program)(void *ctx, uint32_t sector_index, uint32_t offset, const void *buf, uint32_t len);
    int (*read)(void *ctx, uint32_t sector_index, uint32_t offset, void *buf, uint32_t len);
    void *ctx;
} focus_store_backend_t;

int  focus_store_init(focus_store_backend_t *be);          /* 扫描两个扇区，选出有效快照 */
int  focus_store_append(const focus_rec_t *rec);           /* 追加一条，必要时覆盖最旧 */
int  focus_store_list(focus_rec_t *out, unsigned max, unsigned *count); /* 按 seq 升序 */
int  focus_store_today(uint32_t day_start_ts, unsigned *cnt, unsigned *minutes);
```

主机测试的 RAM 后端只需 8 KB 数组，且可以加一个 `fail_after_n_bytes` 字段模拟断电。

---

## 5. 提示音：第三技术点（复用已验证写法，不重写）

`peripheral_lab/src/lab_game_sound.c`（190 行）是仓库里已经跑通过的送音实现，本项目**照它的结构写一份精简版 `focus_chime.c`**，而不是从零发明：

| 要点 | 具体做法 | 为什么 |
| --- | --- | --- |
| PCM 来源 | 离线用 Python 生成三声短鸣（16 kHz / 单声道 / PCM16）写成 `const int16_t` 数组放 flash | 送音线程里绝不计算 `sin`，避免浮点与实时性风险 |
| 线程 | `rt_thread_create("chime", worker, NULL, 4096, 18, 10)`，优先级 18 高于工作线程 20、低于 UI 19 | 播完即退出，不常驻 |
| 取消 | 单槽 `pending` + `generation` 号；新请求覆盖旧请求 | 连续两次到时时不叠加播放 |
| 分块 | 每次写 10 ms（160 采样） | 让出 CPU，UI 不卡 |
| 收尾 | `AUDIO_IOCTL_FLUSH_TIME_MS` + 完整 PCM 时间 + 200 ms 余量 | 否则最后一块被截断 |
| 失败 | `audio_open2` 失败 → 置 `available=false`，本次静音，**不回写业务状态** | 手册要求「失败行为」明确；声音失败不能让计时结果变错 |
| UI 线程 | **从不等待**播放完成 | 手册 6.2 |

**关键约束**：`lab_audio.c` 的 `lab_audio_play_volume()` 是**阻塞式**的（内部 `while (offset < samples)` 直到播完）。若在 UI 线程或工作线程直接调用，界面会卡 3 秒。**必须放在独立线程**。这一条要写进代码注释，也是答辩可讲的设计取舍。

---

## 6. 模块划分、目录与分工

### 6.1 目录结构（在 `peripheral_lab` 内新增，不破坏现有结构）

```
peripheral_lab/
├── src/
│   ├── focus/
│   │   ├── focus_model.c        # 纯 C 状态机 + 时间账本（无 RTOS 依赖）
│   │   ├── focus_model.h
│   │   ├── focus_store.c        # 双扇区快照 + 后端适配
│   │   ├── focus_store.h
│   │   ├── focus_store_flash.c  # 板端后端（erase/program/read → SDK 接口）
│   │   ├── focus_chime.c        # 提示音线程（波形运行时生成，无 PCM 数组）
│   │   ├── focus_chime.h
│   │   ├── focus_app.c          # 工作线程 + 快照发布 + 编排
│   │   ├── focus_app.h
│   │   ├── focus_ui.c           # LVGL 页面
│   │   ├── focus_ui.h
│   │   ├── focus_main.c         # 启动/关闭/显隐入口
│   │   ├── focus_main.h
│   │   ├── focus_preflight.c    # preflight_flash / focus_selftest 调试命令
│   │   └── ...（头文件同上，共 14 个）
│   ├── SConscript               # 加一行 Glob('focus/*.c')
│   └── ...（既有文件不动）
├── tests/
│   ├── focus_model_test.c       # 主机：状态迁移穷举 45 组 + 时间账本
│   ├── focus_store_test.c       # 主机：RAM 后端 + 逐字节断电注入
│   ├── focus_ui_test.c          # 主机：真 LVGL 渲染 11 个状态 + 越界断言
│   ├── sdk_stub/                # 6 个替身头文件，让板端代码在主机上过语法检查
│   ├── run_host_tests.sh        # L1/L2 一键回归
│   ├── run_focus_ui.sh          # L3 界面渲染（--png 出图）
│   ├── check_board_sources.sh   # 不需要交叉工具链的语法检查
│   └── build_board.sh           # 一键交叉编译（含两个环境坑的解法）
└── docs/
    └── preflight-{flash,rtc,audio}.md   # 三条预研的记录模板
```

### 6.2 分工

**2 人（本项目采用）**：按「纯逻辑 / 板端体验」切，切面正好落在已经冻结的头文件上。

| | A（正确性） | B（体验与集成） |
| --- | --- | --- |
| **代码** | `focus_model.h/.c`<br>`focus_store.h/.c`<br>`focus_store_flash.h/.c` | `focus_ui.h/.c`<br>`focus_chime.h/.c`<br>`focus_app.h/.c`<br>`focus_main.c` |
| **测试** | L1 主机逻辑、L2 主机模块<br>T-11 状态穷举、T-13 断电注入 | L3 交叉编译、L4 板端、L5 整机<br>T-12、T-14~T-20、N-01~N-07 指标 |
| **文档** | 需求规格 §3 必达条款、测试报告 §L1/L2 | 方案设计三图、测试报告 §L3~L5、答辩 PPT |
| **预研** | P2（flash 写保护） | P1（RTC 断电）、P3（音频阻塞） |

**为什么这样切**：A 的三个文件**不 include 任何 RTOS/LVGL 头文件**，B 的三个文件全部依赖 RTOS。
两人之间只有一个方向：B 调 A 的接口，A 不需要知道 B 存在。所以 A 可以在没有开发板的情况下
用主机测试推进，B 可以拿 A 冻结的头文件先写 UI（用假数据）。**W2 结束时 `focus_model.h` 与
`focus_store.h` 冻结，之后两人并行不互相阻塞**——这句话本身就是答辩时回答「两人怎么协作」的答案。

**共同**：需求规格、方案设计、联调、答辩预演。每周固定一次 30 分钟同步（对齐接口变更 + 交换证据文件）。

**个人成绩怎么归属（手册 6.3 要求每人能指出本人代码 + 关联提交）**：
A 的提交集中在 `src/focus/focus_model*`、`focus_store*`、`tests/focus_model_test.c`、`tests/focus_store_test.c`；
B 的提交集中在 `src/focus/focus_ui*`、`focus_chime*`、`focus_app*`、`focus_main.c`、`tests/sdk_stub/`、`check_board_sources.sh`。
两人都要在开发日志里写「本人负责的模块 + 决策 + 验证方式」，不要只写「一起做的」。

**不再列 1 人和 3 人方案**：团队已确定为 2 人。手册允许 1–5 人，但本项目的工作量
按 2 人切正好；如果后续加人，优先让他做「测量与文档」（N-01~N-07 全部指标 + Git 归档），
而不是拆功能——手册原话「多人团队增加工作量时，优先深化体验、测试与配套能力，而不要随意拼接功能」。

### 6.3 Git 协作约定（两人必须提前定，否则 W3 会打成一团）

仓库：`https://github.com/lxf-nb/focus-timer`（已建，`master` 为默认分支，tag `v0.1.0` 已推送）。

**分支模型（比 GitFlow 简单，够用）**：

| 分支 | 谁用 | 规则 |
| --- | --- | --- |
| `master` | 只读 | 只接受来自 `feat/*` 的合并；**每次合并必须主机测试全绿** |
| `feat/model`、`feat/store` | A | A 的全部工作 |
| `feat/ui`、`feat/chime`、`feat/app` | B | B 的全部工作 |
| `feat/docs` | 两人共用 | 文档改动，避免和代码提交混在一起 |

**为什么不用直接推 master**：手册要求「保留完整 Git 提交历史」且个人成绩按「本人负责的代码文件 + 关联提交」认定。
直接推 master 会让两人的提交交错，答辩时很难说清哪次提交是谁的。分支 + PR 合并会留下 `Merge pull request` 记录，
一眼能看出归属。

**提交规范**（照现有历史继续写，中英文都行但要对齐前缀）：

```
<模块>: <做了什么>
```

| 前缀 | 例子 |
| --- | --- |
| `模型:` / `存储:` | `模型: 修复 ABORT 实际时长算成 0 的问题` |
| `UI:` / `提示音:` | `提示音: 改成运行时生成波形，去掉离线 PCM 数组` |
| `集成:` | `集成: focus_app 工作线程接入模型` |
| `测试:` | `测试: 补 T-13 断电注入的 113 个字节位置` |
| `文档:` | `文档: 需求规格 §3 补 R-11 记录持久化` |
| `修复:` | `修复: focus_app.c 缺 rtdevice.h` |

**三条硬规则**：

1. **一次提交只做一件事**。不要把「改 UI」和「修存储 bug」混在一次提交里——W5 回归时无法单独回滚。
2. **合并前必须跑 `./run_host_tests.sh` 与 `./check_board_sources.sh`**，两个都绿才能合。这两条命令不需要开发板，
   所以没有「我这边没板子测不了」的借口。
3. **不许 `push --force` 到 `master`**。历史被改写后 `git bundle` 归档就对不上了。

**每周同步的固定动作**（30 分钟）：
① 各自 `git log --oneline --author=<自己>` 过一遍本周提交；② 对齐接口有没有变（变了要当场改另一方）；
③ 交换本周证据文件（截图、串口日志、测量数据）到 `docs/evidence/`；④ 更新开发日志。

---

## 7. 预研（P1–P3）：第 1 周必须做完，否则方案要改

> 手册 4.3：「资料中的'支持'或主机运行结果不能替代所需的板端证据」。以下三条都是**决定方案形态**的未知数，必须在写代码前用最小实验消掉。

### P1 · RTC 断电后是否保持（决定记录时间戳能否用）

- **为什么必须做**：指导手册原文「开发板未提供震动马达/TF 卡/电池」。没有电池，RTC 备份域可能靠超级电容撑几秒，也可能直接掉。若不保持，记录时间戳会变成 1970。
- **做法**：写一个 20 行测试——`rtc` 设成 `2026-12-01 12:00:00` → 读回确认 → 拔 USB → 等 10 分钟 → 上电读 RTC → 打印。
- **判据**：误差 ≤ 2 秒视为保持；回到 1970 或乱值视为不保持。
- **两种结果都不改必达范围**：
  - 保持 → 记录带真实时间戳，`LOG` 页显示 `12-01 12:25`。
  - 不保持 → 记录 `ts=0`，`LOG` 页显示 `--:--`，并**按 `seq` 排序**而不是按时间排序。需求 R-11 已预留这条。
- **产出**：`docs/preflight-rtc.md`，含日期、步骤、原始串口日志、结论。

### P2 · flash 写入路径（接口已核实，预研只剩「写保护」一个未知数）

接口在 §4.1.1 已经查清，**不再是未知数**。预研 P2 因此缩小为一件事：**这块板子的 `FS_REGION` 是否被写保护**。

- **做法**：在工程里加一个临时命令，对 `FS_REGION_START_ADDR`（`0x129A0000`）之后第 1 个扇区做「读 → 擦 → 写 20 B → 读回比对」：
  ```c
  uint8_t buf[20] = {1,2,3, /* ... */};
  uint8_t rb[20] = {0};
  rt_flash_erase(FS_REGION_START_ADDR, SPI_NOR_SECT_SIZE);          /* 必须 4 KB 对齐 */
  rt_flash_write(FS_REGION_START_ADDR, buf, sizeof(buf));           /* 写无对齐要求 */
  rt_flash_read(FS_REGION_START_ADDR, rb, sizeof(rb));
  RT_ASSERT(memcmp(buf, rb, sizeof(buf)) == 0);
  ```
- **判据**：读回一致 → 路线 A 成立，直接开工。`rt_flash_write` 返回 0 或 `rt_flash_erase` 返回非 `RT_EOK` → 视为被保护。
- **失败预案**：先试 `rt_flash_remove_protect(addr)` / `rt_flash_disable_protect(addr)`（`drv_flash.h:117/124/131` 三个保护相关接口）；仍失败才改走 §4.1 的路线 B。
- **顺带要记的数据**：单次 4 KB 擦除耗时、单次 20 B 写入耗时（用 `rt_tick_get()` 前后差）。这两个数直接进测试报告，也是「擦除期间中断被关多久」的实测依据。
- **产出**：`docs/preflight-flash.md`，含接口名、示例代码、实测日志、耗时数据。

### P3 · 音频通路与阻塞行为（决定提示音线程模型）

- **做法**：调用 `lab_audio_play_volume()` 播 3 秒音，同时在 UI 上跑一个动画；观察动画是否卡住。
- **要确认**：`audio_open2` 失败时返回什么（NULL）、失败后能否重试、播放期间 UI 是否掉帧。
- **产出**：`docs/preflight-audio.md`。

> **预研不是产品**。三条预研加起来不超过 1 人天，但它们决定了后面 4 周不会返工。

---

## 8. 测试方案

### 8.1 分层（严格按手册 7.1 的顺序）

| 层 | 测什么 | 在哪跑 | 覆盖用例 |
| --- | --- | --- | --- |
| L1 独立逻辑 | 状态机 45 组迁移、时间账本、mm:ss 格式化、CRC | PC `gcc` | T-10, T-11, T-15, T-18 |
| L2 模块接口 | 存储追加/覆盖/断电恢复；后端契约 | PC `gcc` + RAM 后端 | T-12, T-13 |
| L3 编译验证 | 目标接口是否存在、类型是否匹配 | SDK 交叉编译 | 全部 |
| L4 板端功能 | 触摸、显示、声音、flash、RTC | 板子 | T-01~T-09, T-14, T-16 |
| L5 整机闭环 | 25 分钟真实会话 × 5 次；断电 × 10 次 | 板子 | T-17 |

**L1/L2 的价值**：它们不需要板子，可以在借板前的两周里就跑起来，而且能覆盖「45 组状态迁移」这种手工点不出来的组合。

### 8.2 用例表（测试报告直接用这张表）

| 编号 | 需求 | 前置 | 步骤 | 预期 | 层 | 状态 |
| --- | --- | --- | --- | --- | --- | --- |
| T-01 | R-01 | 冷启动 | 观察 3 秒 | 首页完整、汇总显示 `0 次 / 0 分钟` | L4 | 未执行 |
| T-02 | R-02 | 首页 | SET → 选 25 → OK；再调到 1 与 99 | 显示正确；1 时 `-1` 置灰；99 时 `+1` 置灰 | L1+L4 | 未执行 |
| T-03 | R-03 | 已选 25 分钟 | START | 状态 RUNNING，`25:00` 起递减，按钮变 PAUSE | L4 | 未执行 |
| T-04 | R-04 | RUNNING | PAUSE，静置 60 秒 | 显示不动；无声音；按钮变 RESUME | L4 | 未执行 |
| T-05 | R-05 | PAUSED | RESUME；再连点 PAUSE/RESUME 10 次 | 从原值继续；连点后状态与末次一致，剩余时间不增加 | L1+L4 | 未执行 |
| T-06 | R-06 | RUNNING 剩 5 秒 | 等待到 0 | 变 DONE、变色、响三声、按钮变 CONFIRM | L4 | 未执行 |
| T-07 | R-06 | 音频通路被占用 | 同上 | 仍进 DONE 并显示 TIME UP，无声音，串口有错误码 | L4 | 未执行 |
| T-08 | R-07 | DONE | CONFIRM | 回 READY，汇总 +1 次 +25 分钟，LOG 多一条 | L4 | 未执行 |
| T-09 | R-08 | RUNNING | STOP → NO；再 STOP → YES | NO 后按原节奏继续；YES 后回 READY 且不计完成 | L4 | 未执行 |
| T-10 | R-09 | DONE | 尝试 START | 按钮置灰，无响应；LOG 仍只有一条 | L1+L4 | 未执行 |
| T-11 | R-10 | 各状态 | 穷举 5 状态 × 9 命令 = 45 组 | 非法组合返回 `-EBUSY` 且字段不变；无崩溃 | L1 | 未执行 |
| T-12 | R-11 | 已有 32 条 | 写第 33 条 | 最旧一条被覆盖，其余顺序不变 | L2 | 未执行 |
| T-13 | R-11 | 写入过程中 | 在写流程的**每一个字节位置**注入断电，共 N 次 | 每次重启后记录集 = 旧快照或新快照，无半条、无 CRC 错条目 | L2 | 未执行 |
| T-14 | R-12 | 已有 3 条 | 断电 10 秒 → 上电，重复 10 次 | 记录与汇总始终一致 | L4 | 未执行 |
| T-15 | R-13 | — | 格式化 0/59/60/3599/5940 秒 | `00:00` / `00:59` / `01:00` / `59:59` / `99:00` | L1 | 未执行 |
| T-16 | R-14 | RUNNING | 手势返回首页，等 2 分钟再回 | 首页状态条显示 `RUNNING mm:ss`；回计时页剩余时间正确 | L4 | 未执行 |
| T-17 | N-01 | 已校准 | 25 分钟会话 × 5 次，同时记录 tick 与 RTC 两个时基 | 两者偏差 ≤ 3 秒（±0.2%），且与手机秒表一致 | L5 | 未执行 |
| T-18 | N-05 | — | RAM 后端模拟 100 轮 × 32 条写满 | 无 CRC 错误，覆盖顺序正确 | L2 | 未执行 |
| T-19 | N-06 | 基线固件 | `rt_memory_info` 对比 | 新增占用 ≤ 24 KB | L4 | 未执行 |
| T-20 | N-07 | 基线固件 | 对比 `main.map` text 段 | 增量 ≤ 32 KB | L3 | 未执行 |

### 8.3 T-13 怎么做（这是本项目最有说服力的一条测试）

```c
/* tests/focus_store_test.c 核心思路 */
static uint8_t g_flash[2 * 4096];      /* 两个扇区 */
static int     g_fail_after = -1;      /* 已写字节数达到此值后，后续写入全部失败 */
static int     g_written;

static int ram_program(void *ctx, uint32_t sec, uint32_t off, const void *buf, uint32_t len)
{
    (void)ctx;
    for (uint32_t i = 0; i < len; i++) {
        if (g_fail_after >= 0 && g_written >= g_fail_after) return -1;  /* 模拟掉电 */
        g_flash[sec * 4096 + off + i] &= *(const uint8_t *)buf + i;     /* NOR 只能 1→0 */
        g_written++;
    }
    return 0;
}

/* 对每个可能的中断点跑一遍 */
for (int cut = 0; cut < total_bytes_of_one_write; cut++) {
    reset_flash();                       /* 恢复到「已有 5 条」的初始快照 */
    g_written = 0; g_fail_after = cut;
    focus_store_append(&rec6);           /* 可能中途"断电" */
    g_fail_after = -1;
    focus_store_init(&be);               /* 模拟重启 */
    assert(store_consistent());          /* 要么 5 条（旧），要么 6 条（新） */
}
```

**为什么这条测试能拿分**：它把「掉电安全」从一个形容词变成了一个可执行的断言，而且完全在主机上跑，不需要反复拔板子。手册 7.2 说「数据产品测试空数据、越界、容量不足和时间异常」——这条正是「时间异常」的正面回答。

### 8.4 指标怎么测（对应需求 §5）

| 编号 | 方法 | 记录什么 | 注意 |
| --- | --- | --- | --- |
| N-01 | tick 与 RTC 双时基 + 手机秒表三方对照，25 分钟 × 5 次 | 每次的 `planned_s`、tick 差值、RTC 差值、秒表差值 | RTC 只有 1 秒分辨率，允许 ±1 秒量化误差 |
| N-02 | 按钮回调首行 `rt_tick_get()`，LVGL 刷新回调再取一次 | 20 次的 P50/P95 | 用 `LOG_I` 打时间戳，不要在回调里 `rt_kprintf` 大段文本 |
| N-03 | 无示波器时：240 fps 手机慢动作录像，数「屏幕变红」到「声音波形出现」的帧数 | 帧数 ÷ 240 | 误差按 ±2 帧（±8 ms）声明 |
| N-04 | 暂停 60 秒 × 10 次 | 恢复后剩余时间与暂停瞬间的差 | 秒表读数取整带来 ±1 秒 |
| N-05 | 主机 100 轮 × 32 条 | 是否有 CRC 错、覆盖顺序是否对 | 见 §8.3 |
| N-06 | `rt_memory_info` 与基线对比 | used / max used | 上电后立刻记一次，跑完 25 分钟再记一次 |
| N-07 | 对比加模块前后的 `main.map` | text 段字节数 | 用 `arm-none-eabi-size` 更快 |

---

## 9. 六周排期（相对周，需按真实校历对齐）

> 手册要求第 19 周前提交、第 18 周归还开发板。下表是「项目第 1–6 周」，请按实际校历把 W1 换成真实日期后贴进开发日志。

| 周 | 目标（必须达成，否则下周返工） | A 在做什么 | B 在做什么 | Gate |
| --- | --- | --- | --- | --- |
| **W1** 立项与预研 | 需求规格 v0.1 定稿；P1/P2/P3 三条预研做完 | P2 flash 写保护实测 | ~~装环境~~ 已完成；P1 RTC 断电 + P3 音频阻塞 | **G1**：P2 必须确认 flash 能写，否则立刻改存储路线 |
| **W2** 纯逻辑与主机测试 | `focus_model` + `focus_store` 写完，主机测试全绿 | 模型 + 存储 + 测试（这是本周全部工作量） | 拿冻结头文件写 `focus_ui`（假数据）+ `focus_chime` + `sdk_stub` 语法检查 | **G2**：T-11 与 T-13 通过；`focus_model.h`/`focus_store.h` 冻结 |
| **W3** 打通板端闭环 v0.1 | 能选时长、开始、暂停、继续、到时响、确认；记录能写能读 | 交叉编译修错、`focus_store_flash` 上板、写记录联调 | `focus_app` 线程、`focus_ui` 接真数据、`focus_main` 集成 | **G3**：完整闭环跑通 1 次，允许界面丑 |
| **W4** 补齐与体验 | 手势导航、LOG 页、今日汇总、DONE 态视觉、异常降级 | 异常路径：写失败降级、扇区损坏恢复、边界时长 | UI 打磨、页面状态、视觉一致性 | **G4**：R-01~R-14 全部可演示 |
| **W5** 测试与调优 | 跑完 T-12~T-20；测 N-01~N-07；修缺陷 | L1/L2 回归 + T-13 重跑（改动后必须重跑） | L3~L5 板端用例 + N-01~N-07 测量 | **G5**：无「未执行」的必达用例 |
| **W6** 冻结与答辩 | 冻结版本、`git bundle`、固件清单、答辩 PPT、预演 | 测试报告 §L1/L2 + 研制总结 | 测试报告 §L3~L5 + 答辩材料 | **G6**：`git bundle verify` 通过 |

**两人排期的三个关键约束**：

1. ~~**W1 必须两个人一起把环境装好**。这是唯一的硬阻塞——`SIFLI_SDK` 为空、`arm-none-eabi-gcc` 缺失、SCons 未装，
   一个人装不上另一个人也编不了。~~ **已完成（2026-12-05）**：交叉编译通过，`git tag v0.2.0`。
   现在 W1 的重点回到「P1/P2/P3 三条预研 + 需求规格定稿」。**队友的机器仍需各自装一遍**，
   照 `README.md` 的「编译固件」一节走，`build_board.sh` 已把坑封装好。
2. **W2 是唯一的「不对等周」**：A 满负荷写逻辑，B 在等 A 的头文件。所以 B 在 W2 的活必须是「不需要真模型」的
   （UI 布局用假数据、提示音不依赖模型、sdk_stub 语法检查）。**如果 B 在 W2 闲了，说明分工没切对。**
3. **W3 之后两人工作量对等**，但 B 的工作更依赖板子。每组只借一块板，**板子默认放在 B 那里**
   （UI 与音频都在他手上），A 需要时提前一天约；A 的主机测试不占板子。

### W1 逐日（最关键的一周）

| 日 | 事项 | 谁 |
| --- | --- | --- |
| D1 | ① ~~装环境~~ **已完成（2026-12-05，交叉编译通过）**，队友机器照 `README.md` 各自装一遍即可；② 读 `peripheral_lab/README.md` 与 `docs/pelican-ride.md`；③ 仓库已建好（`https://github.com/lxf-nb/focus-timer`），确认两人都能 clone 与 push；④ 跑通基线固件并烧录到板子；⑤ 确认烧录方式（用 SDK/CodeKit 的完整下载配置，不要单写 bin） | 两人 |
| D2 | 做 P2（flash 写入）——**先做这个**，因为它最可能推翻设计 | A |
| D3 | 做 P1（RTC 断电）、P3（音频阻塞） | B（A 协助看 `drv_rtc.c`） |
| D4 | 写需求规格 v0.1；画三张图 | A 写 §3 条款，B 画三图 |
| D5 | 立项会：讲清「不做断电续计」的理由；确认必达范围 | 两人 |
| D6–D7 | A 起 `focus_model.c` + 主机测试；B 起 `focus_ui.c` 骨架（假数据）+ `sdk_stub` | 并行 |

> **顺序理由**：P2 若失败，整个存储方案要换；先做最可能失败的事。

---

## 10. 风险登记册

| # | 风险 | 概率 | 影响 | 触发信号 | 预案 |
| --- | --- | --- | --- | --- | --- |
| 1 | flash 无法直接写 `FS_REGION` | 中 | 存储要改路线 | P2 返回错误 | 走路线 B（工程内 `custom_mem_map.h` 覆盖 + FAL 分区）；最坏退回「记录存 RAM，只保证本次上电」，并在需求变更里如实降级 |
| 2 | RTC 断电不保持 | 中高 | 时间戳无效 | P1 读回 1970 | 记录 `ts=0`，按 `seq` 排序显示 `--:--`（R-11 已预留） |
| 3 | 提示音阻塞 UI | 中 | 体验差、答辩被问 | P3 观察动画卡顿 | 独立线程 + 10 ms 分块（§5） |
| 4 | 到时重复响 / 重复记记录 | 中 | 数据错误 | 一次会话出现两条记录 | 边沿判定 + `DONE` 态拒收（§3.3），T-10 覆盖 |
| 5 | 长时段误差超 3 秒 | 低 | N-01 不达标 | T-17 实测偏差大 | 先查是否用 tick 差值（应无累积误差）；再查是否有人用 `rt_thread_mdelay` 累加记账 |
| 6 | 功能太薄，答辩没故事 | 中 | 分数不高 | W4 结束时只能说「就是个计时器」 | 把 §0 的三个技术点做成答辩主线；补 X-03（7 日柱状图）增加视觉证据 |
| 7 | 开发板只有一块，第 18 周要还 | 确定 | 无法继续调试 | — | W6 前完成全部板端测试；之后只做文档与答辩；提前备份固件与录屏 |
| 8 | SDK 环境没装好 | ~~高（已确认）~~ **已消除** | 无法编译 | — | 2026-12-05 已配置完成并交叉编译通过，见 §10.1。残留风险降为「换机器/换同学电脑要重装」 |

### 10.1 环境现状（2026-12-05 已配置完成，交叉编译通过）

| 项 | 状态 | 证据 |
| --- | --- | --- |
| SDK 源码 | **已就位** | `D:\SiFli-SDK\v2.5.1\`，`.version` 内容 `MAJOR=2 / MINOR=5 / REV=1` |
| SDK 环境管理方式 | **新版 `sdk_env.py` + `uv`** | SDK 已改用 `export.sh` → `uv run tools/sdk_env.py export`；`set_env.bat` 是旧路径，不要再用 |
| `SIFLI_SDK` | **已可用** | `source /d/SiFli-SDK/v2.5.1/export.sh` 后为 `D:\SiFli-SDK\v2.5.1` |
| 交叉工具链 | **已安装** | `C:\Users\33373\.sifli\tools\arm-none-eabi-gcc\14.2.1\bin`，`arm-none-eabi-gcc 14.2.Rel1 (14.2.1 20241119)` |
| SCons | **已安装** | `C:\Users\33373\.sifli\envs\default\<hash>\python\Scripts\scons.exe`，`v4.10.1` |
| `uv` | 已装 | `C:\Users\33373\.local\bin\uv.exe`，`0.13.0` |
| 编译结果 | **通过** | `main.bin` 1,538,492 B、`main.elf` 14,786,720 B；7 个 `focus_*.o` 全部生成，`main.map` 中 18 处 `focus_` 符号 |

**两个必须记住的坑**（`peripheral_lab/tests/build_board.sh` 已封装）：

1. **中文路径**：工作区 `E:\嵌入式期末` 含中文。SDK 的 `tools/build/building.py:3143`
   用 `open(os.path.join(build_dir,'Kconfig'),'w')` 写文件**不指定编码**，Windows 默认 GBK；
   而 `kconfiglib` 按 UTF-8 读 → `Malformed utf-8 in 'build_*/Kconfig'`。
   **解法：`export PYTHONUTF8=1`**。
2. **参数泄漏**：`source export.sh` 时 `"$@"` 是**调用脚本**的位置参数，
   会把 `clean` 传进 `sdk_env.py` → `error: unrecognized arguments: clean`。
   **解法：source 前 `set --` 清空，之后恢复**。

**另一个真实的编译错误**（主机语法检查没抓到，交叉编译才暴露）：
`focus_store_flash.c` 里 `#include "drv_flash.h"` 排在 `rtthread.h` 之前 →
`drv_flash.h` 用到 `rt_err_t` 但自己不 include `rtthread.h` → `unknown type name 'rt_err_t'`。
已把 `rtthread.h` 提到最前并加注释说明原因。

**教训**：`tests/sdk_stub/` 的替身头文件只抄了用得到的声明，没有复现 SDK 头文件之间的
隐式依赖顺序。**替身能证明「符号用对了」，不能证明「包含顺序对了」**——后者只能靠交叉编译。

---

## 11. 交付物清单

### 11.1 必须交（对照手册 9.2）

| 类别 | 具体内容 |
| --- | --- |
| 源码 | `peripheral_lab` 完整工程 + 新增 `src/focus/` + `tests/focus_*` + `tests/sdk_stub/` + 四个构建/测试脚本（提示音波形运行时生成，不需要离线 PCM 数组） |
| Git 历史 | 完整提交历史，`git tag -a v1.0.0`；**不得压成一个提交** |
| Git bundle | `git bundle create focus.bundle --all` + `git bundle verify` 输出截图 |
| 文档 | 需求规格、方案设计（三图）、测试报告、研制总结（四份，手册要求）+ 开发日志（手册 6.3） |
| 固件 | 可烧录 `.bin`/`.elf` + 烧录配置 + **固件清单**（对应提交号、构建配置、SHA256） |
| 测试证据 | 截图、串口日志、录屏，按 T-xx 编号命名，放 `docs/evidence/` |
| 构建说明 | SDK 版本、`set_env` 步骤、编译命令、烧录命令 |

### 11.2 建议额外准备（答辩加分）

- `docs/evidence/T-13-powerloss.txt`：断电注入测试的完整输出（这一条最能体现工程功底）
- 一段 90 秒的演示录屏：从冷启动到记录持久化，一镜到底不剪辑
- `docs/measurements.md`：N-01~N-07 的原始数据表（不是结论，是数据）
- 一张「已知限制」页：把 §7 的限制正面列出来（手册 9.1 要求「列出已知限制」）

---

## 12. 答辩预演（把答案写成一句话）

| 问题 | 答案要点 |
| --- | --- |
| 为什么不用定时器每 100 ms 减一次？ | 会丢拍且误差累积；我们用 `rt_tick_get()` 的绝对差，线程晚醒自动补回（§3.2） |
| 你怎么证明它准？ | 两个独立时基（tick 与 RTC）互校 + 手机秒表第三方，25 分钟 × 5 次，偏差 ≤ 3 秒（T-17） |
| 拔电会丢数据吗？ | 双扇区快照，header 最后提交；主机上在每个写入字节处注入断电，永远恢复成旧或新快照（§4.3, T-13） |
| 为什么不用文件系统？ | 记录定长定量（32 条 × 20 B），文件系统带来挂载、碎片、掉电一致性等额外面；40 行扇区代码更可控，也更好证明 |
| 这样写 flash 会不会写坏？ | 每条记录一次 4 KB 擦除，每天 32 次，10 万次寿命约 8.5 年（§4.3） |
| 播放提示音为什么不会卡界面？ | 独立线程 + 10 ms 分块 + 单槽取消；UI 线程从不等待（§5） |
| 到时会不会响两次？ | 用剩余时间的上升沿判定，`DONE` 态拒收后续到时事件（§3.3） |
| 暂停期间返回首页会怎样？ | 模型在独立线程，页面销毁不影响；首页显示状态条（R-14） |
| 为什么不做断电续计？ | 板上无电池；RTC 备份域供电未验证；宁可少一个功能，不做一个不可靠的承诺（§1.4） |
| 你个人做了什么？ | 指向具体文件 + 关联提交号 + 对应测试编号（每人必须准备） |
| 用了 AI 吗？ | 如实说明用在哪些环节，并给出「采纳了什么、修正了什么错、用哪个测试验证了」（手册 6.3 的写法） |

---

## 13. 如果时间不够，砍什么

优先级从高到低，砍的时候从下往上砍：

1. **必达核心**（不能砍）：R-03/04/05/06/07 + T-11 + T-13 + N-01
2. **数据闭环**：R-11/12 + T-14
3. **体验**：R-01/02/08/14、DONE 态视觉
4. **拓展 X-01~X-05**（全砍也不影响必达）
5. **指标测量 N-02/03/04/05/06/07**（可收窄为「只测 N-01 与 N-06」，但要在文档里说明为什么收窄）

**绝对不能砍的两件事**：T-11（状态机穷举）和 T-13（断电注入）。它们成本低（各半天），但对「工程质量 20 分」的贡献最大。
