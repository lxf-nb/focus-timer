# 实验方案：专注计时器 Pro

> 本文只写**方案**：产品怎么闭环、系统怎么分层、三个技术点怎么设计、模块怎么划分、风险怎么兜。
> 需求编号（R-xx / X-xx / N-xx）见《产品需求规格-专注计时器Pro.md》；测试用例与实测结果见《测试报告》和《板端验证记录》。
> 平台：黄山派 SF32LB52（`sf32lb52-lchspi-ulp`）、SiFli SDK v2.5.1、RT-Thread、LVGL v9、390×450 AMOLED。

---

## 1. 产品闭环

> 上电 → 选 25 分钟 → 开始 → 秒数递减 → 暂停停住 → 继续接着走 → 到时响铃（三声一组循环，确认即停） → 确认 → 首页显示「今天 1 次 / 25 分钟」→ 拔电重上电 → 记录还在。

这条链路必须在单块开发板、不接任何外设的情况下跑通；任何一步需要外接模块，都算方案有问题。

---

## 2. 系统设计

### 2.1 系统架构（交付图 1）

```mermaid
graph TB
    subgraph APP["应用层（本项目新写）"]
        MODEL["focus_model.c<br/>纯 C 状态机 + 时间账本<br/>无 RTOS/LVGL 依赖"]
        APP["focus_app.c<br/>工作线程 · 快照发布 · 编排"]
        UI["focus_ui.c<br/>LVGL v9 页面与手势"]
        CHIME["focus_chime.c<br/>提示音播放线程"]
        STORE["focus_store.c<br/>记录环形存储 + 后端接口"]
    end

    subgraph BASE["工程层（peripheral_lab 骨架）"]
        SKEL["SDK 工程配置 + src/focus"]
    end

    subgraph SYS["系统层（SDK / RT-Thread）"]
        TICK["rt_tick_get()<br/>1000 Hz 单调时基"]
        RTC["rt_device rtc<br/>独立时基（打时间戳）"]
        FLSH["NOR flash 扇区<br/>erase 4 KB / 按字节写"]
        AUD["audio_server"]
        LV["LVGL v9 + littlevgl2rtt"]
        TOUCH["触摸输入"]
    end

    UI -->|"用户意图：START/PAUSE/STOP/SET<br/>（只发命令，不改状态）"| APP
    APP -->|"调用纯函数，返回新状态"| MODEL
    APP -->|"快照<br/>status + revision + remaining_ms"| UI
    APP -->|"到时触发一次"| CHIME
    APP -->|"会话结束：追加一条记录"| STORE
    CHIME -->|"audio_open2 / audio_write"| AUD
    CHIME -->|"播放失败 → 静音本次，不改结果"| APP
    STORE -->|"erase / program / read"| FLSH
    MODEL -->|"now_ms = rt_tick_get()"| TICK
    APP -->|"读一次日历，写记录时间戳"| RTC
    UI --> LV
    UI --> TOUCH
```

**关键接口（写清楚才叫架构图，不是框图）**

| 生产者        | 消费者        | 数据     | 格式 / 单位                                                               | 更新周期           | 同步方式                        |
| ------------- | ------------- | -------- | ------------------------------------------------------------------------- | ------------------ | ------------------------------- |
| `focus_ui`    | `focus_app`   | 用户命令 | `enum {START, PAUSE, RESUME, STOP, CONFIRM, SET_MIN}` + `uint8_t minutes` | 事件驱动           | 直接调用（处理 O(1)，不含 I/O） |
| `focus_app`   | `focus_ui`    | 状态快照 | `{state, revision, remaining_ms, planned_s, today_count, today_min}`      | 100 ms 或被命令触发 | 互斥锁内整份复制                |
| `focus_app`   | `focus_chime` | 播放请求 | `uint8_t pattern`（0=完成三声上行，1=放弃两声下行，2=按键一声）            | 到时开始，最长 30 s | 单槽待播 + 会话号               |
| `focus_app`   | `focus_store` | 记录     | `focus_rec_t`（16 B，见 3.2）                                             | 每次会话结束 1 次  | 同步调用（工作线程内）          |
| `focus_store` | flash         | 扇区快照 | 4 KB / 扇区，2 个扇区                                                     | 每次记录 1 次      | 同步                            |

**核心设计决策：`focus_model.c` / `focus_store.c` 不 include 任何 RT-Thread、LVGL 头文件**，时间由调用方注入。这样状态机和账本可以在 PC 上用 gcc 编译、用断言穷举状态迁移；硬件不在手边也能推进，板端只替换 flash 后端。

### 2.2 数据流（交付图 2）

```mermaid
graph LR
    subgraph IN["输入"]
        BTN["触摸按钮<br/>（UI 线程）"]
        TICK["rt_tick_get()<br/>uint32 ms，单调"]
        RTCIN["rtc 设备<br/>time_t 秒"]
    end

    subgraph CORE["处理（工作线程）"]
        ACC["时间账本<br/>remaining = planned<br/>− (accum + now − start)"]
        SM["状态机<br/>READY/RUNNING/PAUSED/DONE"]
        FMT["格式化 mm:ss<br/>向上取整"]
        REC["组装记录<br/>planned_s / actual_s / result / ts"]
    end

    subgraph OUT["输出"]
        SCR["AMOLED 390×450<br/>大号时间 + 状态色"]
        SPK["喇叭<br/>三声一组，最长 30 秒"]
        FL["flash 双扇区快照"]
    end

    BTN -->|"命令 + 参数"| SM
    TICK -->|"now_ms"| ACC
    SM -->|"running / paused / start_ms"| ACC
    ACC -->|"remaining_ms"| FMT
    FMT -->|"字符串，仅 revision 变化时重绘"| SCR
    ACC -->|"remaining == 0 上升沿"| SM
    SM -->|"进入 DONE，仅一次"| SPK
    SM -->|"进入 READY 前"| REC
    RTCIN -->|"ts（可能无效 → 记 0）"| REC
    REC -->|"16 B 记录"| FL
```

### 2.3 状态机（交付图 3）

```mermaid
stateDiagram-v2
    [*] --> READY

    READY --> RUNNING : START / 启动时基，remaining=planned
    RUNNING --> PAUSED : PAUSE / 累加已用，冻结显示
    PAUSED --> RUNNING : RESUME / 重设 start_ms
    RUNNING --> DONE : remaining 减到 0 / 响铃，只触发一次
    DONE --> READY : CONFIRM / 写记录，更新今日汇总
    RUNNING --> CONFIRM_ABORT : STOP / 弹确认
    PAUSED --> CONFIRM_ABORT : STOP / 弹确认
    CONFIRM_ABORT --> RUNNING : NO / 原节奏继续推进
    CONFIRM_ABORT --> PAUSED : NO / 保持暂停
    CONFIRM_ABORT --> READY : YES / 记一条 ABORT
    READY --> RECORDS : RECORDS 按钮 / 左滑
    RECORDS --> READY : BACK / 右滑
    DONE --> DONE : START（置灰，无效）
```

`RECORDS` 是**界面层**整屏（首页右上角按钮或左滑进入），不参与 `focus_model` 的 5 状态迁移；打开时计时照常走。

**四个必须回答的边角问题（手册 5.3）**：

| 问题                     | 方案答案                                                                                                        |
| ------------------------ | --------------------------------------------------------------------------------------------------------------- |
| 连续点击开始会怎样？     | `RUNNING` 下 START 已变 PAUSE；误触时 `focus_model_apply(START)` 在非 `READY` 返回 `-EBUSY`，字段零变化         |
| 重复请求会怎样？         | 所有命令幂等：对已 `PAUSED` 的会话再发 PAUSE，`accum_ms` 不变                                                   |
| 到时后迟到的回调会怎样？ | 到时用「上一帧 remaining > 0 且本帧 == 0」的上升沿；`DONE` 不再接受到时事件；提示音用会话号，旧请求不覆盖新请求 |
| 返回页面后会怎样？       | 模型在独立线程，页面销毁不影响；首页状态条显示 `RUNNING mm:ss`                                                  |

---

## 3. 三个关键设计

### 3.1 时间账本（第一技术点）

**不采用**「每 100 ms 减一次」：定时器被高优先级任务挤占会丢拍，误差累积，且暂停/继续要维护额外标志。

**方案：只维护两个时刻，不维护会变的「剩余秒数」**

- 模型只存三个量：`planned_ms`、`accum_ms`（已结算的运行时长）、`start_ms`（本段起点，仅 RUNNING 有效）。
- 剩余时间每次现算：`remaining = planned_ms − (accum_ms + (now − start_ms))`。
- **误差不累积**：工作线程晚醒 300 ms，下次算出的值自动补回；线程只负责显示和发现到零。
- **无符号减法天然处理回绕**：`(uint32_t)(now − start)` 在 49.7 天回绕点仍正确。
- **暂停只需一次结算**：PAUSE 时 `accum += now − start`；RESUME 时 `start = now`，没有第二套标志。
- **到时判定用上升沿**：`prev_remaining > 0 && remaining == 0` 才触发一次；否则 DONE 态每 100 ms 会重复响。
- 时间来源由调用方注入 `now_ms`，模型自身不调用 `rt_tick_get()`。

**工作线程参数**

| 项       | 取值                    | 理由                                   |
| -------- | ----------------------- | -------------------------------------- |
| 栈       | 3072 B                  | 只做算术 + 一次格式化 + 一次锁，无 I/O |
| 优先级   | 20（低于 UI 主线程 19） | 界面优先；模型晚一点不影响准确性       |
| 周期     | 100 ms                  | 与 UI 刷新同周期；显示抖动 ≤ 100 ms，到零响应 ≤ 100 ms |
| 让出方式 | `rt_thread_mdelay`      | 不忙等                                 |

### 3.2 记录存储（第二技术点）

**硬件事实**：分区表里 `FS_REGION` 为 4 MB（`0x129A0000`），但 `custom_mem_map.h` 的 FAL 表只登记了 `dfu` 与 `ble`，`FS_REGION` 未登记；而 `custom_mem_map.h` 在构建目录里，属于生成物，不能改。因此有两条路线：

| 路线          | 做法                                                                                                       | 取舍                                                                |
| ------------- | ---------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------- |
| **A（采用）** | 直接用 BSP 的 `rt_flash_read/write/erase` 操作 `FS_REGION_START_ADDR` 之后的扇区，不经过 FAL、不改生成文件 | SDK 例程即如此；无 FlashDB 依赖，代码最少；写入路径已在板端实测通过 |
| B（备选）     | 工程内自维护 `custom_mem_map.h` 覆盖 SDK 默认，给 FAL 加第三分区                                           | 走标准路径，但覆盖生成文件需额外说明理由，且多一层依赖              |

路线 A 的依据：`drv_flash.h:58/67/77` 声明三个接口；`drv_flash.h:18` 定义 `SPI_NOR_SECT_SIZE 4096`；官方例程 `example/rt_device/nor_flash/src/main.c:16-17` 直接拿 `FS_REGION_START_ADDR` 作参数。擦除要求地址与长度 4 KB 对齐（两个扇区天然对齐），写入无对齐要求；`rt_flash_write/erase` 内部已加锁，但擦除期间会关中断，因此不能放在 UI 线程。

**记录格式：定长 16 B，32 条环形**

| 字段        | 类型 | 说明                               |
| ----------- | ---- | ---------------------------------- |
| `seq`       | u32  | 单调递增，用于排序、去重与判新旧   |
| `ts`        | u32  | 结束时刻 Unix 秒；RTC 不可用时为 0 |
| `planned_s` | u16  | 计划时长（秒）                     |
| `actual_s`  | u16  | 实际时长（秒）                     |
| `result`    | u8   | 1=DONE，2=ABORT                    |
| —           | 3 B  | 对齐填充                           |

32 × 16 B = 512 B，一个 4 KB 扇区装得下。扇区 header 16 B：`magic(4) + version(2) + count(2) + gen(4) + crc32(前 12 B)(4)`。

**双扇区快照：用「提交头」保证掉电原子性**

两个 4 KB 扇区互为备份。每次追加：

1. 读两个 header，选 `gen` 更大且 CRC 正确的作为**当前**，另一个作为**目标**；
2. 擦除目标扇区；
3. 把「当前快照的记录 + 新记录」写入目标扇区记录区（**不写 header**）；
4. 最后写目标扇区 header（`count`、`gen+1`、`crc`）。

第 4 步写完 header 之前掉电：目标扇区 header 是 `0xFF` 或 CRC 不符 → 判无效 → 回退旧扇区，数据是写入前状态；写完则新快照生效。**任何时刻最多一个有效扇区，且一定是完整的旧快照或新快照，不存在半条记录。**

**为什么用 `gen` 而不是最大 `seq` 判新旧**：环形覆盖后 `seq` 起点会往前跳（32 条满后丢最旧），比 `seq` 会选错扇区；`gen` 每次提交 +1、只增不减，才是可靠的「代号」。

**磨损核算**：每条记录一次 4 KB 擦除；每天 32 条 → 每扇区 16 次/天 → 一年约 5,840 次 → 10 万次寿命约 **17 年**，远超课程周期。

**后端抽象**：存储只依赖 `erase/program/read` 三个函数指针 + `ctx`。板端后端转调 `rt_flash_*`；主机后端用 8 KB RAM 数组，并加 `fail_after_n_bytes` 在任意字节位置模拟掉电（用于验证上面的原子性论证）。

### 3.3 提示音（第三技术点）

**方案：运行时合成三角波，不占 flash、无离线 PCM 数组**

- 16 kHz / 16 bit / 单声道，10 ms = 160 采样一块；相位累加器生成三角波，首尾 20 ms 淡入淡出防「啪」声。
- 独立音频线程（优先级 18，高于工作线程 20、低于 UI 19），每块写 10 ms，写完让出 CPU。
- 单槽待播 + 会话号：新请求覆盖旧请求，最多 10 ms 静音切换，不会「上一轮声音还在响」。
- 「时间到」按闹钟处理：同一组三声循环播放，组间约 1.5 s，**最长 30 s 自动停**；`CONFIRM`/`ABORT_YES` 调 `focus_chime_stop()`（会话号 +1），当前块播完即退出（≤ 10 ms 量级）。
- `audio_open2` 失败 → 置 `available=false`，本次静音，**不回写业务状态**，DONE 与记录照常。
- UI 线程从不等待播放完成。
- 该方案把提示音 bss 从静态 PCM 数组的 19 KB 降到约 0.3 KB（实测 focus 模块 bss 8.5 KB）。

---

## 4. 模块划分

```
peripheral_lab/src/focus/          # 共 15 个文件（8 个模块）
├── focus_model.c/.h               # 纯 C 状态机 + 时间账本（无 RTOS 依赖）
├── focus_store.c/.h               # 环形记录 + 双扇区快照 + 后端接口
├── focus_store_flash.c/.h         # 板端后端（转调 rt_flash_*）
├── focus_chime.c/.h               # 三角波合成 + 播放线程
├── focus_app.c/.h                 # 工作线程编排 + 快照发布
├── focus_ui.c/.h                  # LVGL 页面与手势
├── focus_main.c/.h                # 启动 / 显隐入口
└── focus_preflight.c              # 串口自检命令（验收辅助）
```

| 模块                | 职责                                     | 依赖                  |
| ------------------- | ---------------------------------------- | --------------------- |
| `focus_model`       | 5 状态迁移、时间账本、结果产出           | 无（纯 C）            |
| `focus_store`       | 追加记录、环形覆盖、双扇区提交、今日汇总 | 后端接口（注入）      |
| `focus_store_flash` | 把后端接口落到 `rt_flash_*`              | RT-Thread / BSP       |
| `focus_chime`       | 波形合成、播放、失败降级                 | audio_server          |
| `focus_app`         | 工作线程、命令应用、锁、快照发布         | model + store + chime |
| `focus_ui`          | 按钮/手势、渲染、只发命令                | LVGL                  |
| `focus_main`        | 生命周期入口                             | app + ui              |
| `focus_preflight`   | 串口自检（存储/音频/RTC/tick）           | 全部                  |

分层原则：UI 不含业务逻辑；只有工作线程写 model/store；`focus_model`、`focus_store` 保持纯 C，主机与板端共用同一份逻辑。

---

## 5. 预研结论（P1–P3）

三条预研都是「决定方案形态」的未知数，结论已落进上面的设计；原始串口日志见《板端验证记录》。

| 预研 | 问题                             | 结论                                                 | 对方案的影响                                                 |
| ---- | -------------------------------- | ---------------------------------------------------- | ------------------------------------------------------------ |
| P1   | RTC 断电后是否保持               | **不保持**（上电回到 2000-01-01）                    | 记录 `ts=0`，记录页显示 `--:--`，按 `seq` 排序；不做断电续计 |
| P2   | `FS_REGION` 是否可写、是否写保护 | **可写**：擦 4 KB 约 1 ms、写 16 B 约 1 ms、回读一致 | 存储采用路线 A，直接 `rt_flash_*`                            |
| P3   | 音频播放是否阻塞 UI              | **阻塞**（原 `lab_audio` 播 3 秒期间界面卡住）       | 提示音必须独立线程 + 10 ms 分块                              |

> 先做最可能推翻设计的一条（P2）：若 flash 不可写，整个存储方案要换路线 B 或降级为 RAM。

---

## 6. 风险与替代

| #   | 风险                         | 概率   | 影响         | 预案                                                                                                           |
| --- | ---------------------------- | ------ | ------------ | -------------------------------------------------------------------------------------------------------------- |
| 1   | flash 无法直接写 `FS_REGION` | 中     | 存储要改路线 | 走路线 B（工程内 `custom_mem_map.h` + FAL 分区）；最坏退为「记录存 RAM，只保证本次上电」并在需求变更中如实降级 |
| 2   | RTC 断电不保持               | 已发生 | 时间戳无效   | `ts=0`、按 `seq` 排序、显示 `--:--`（R-11 已预留）                                                             |
| 3   | 提示音阻塞 UI                | 已确认 | 体验差       | 独立线程 + 10 ms 分块 + 会话号取消（3.3）                                                                      |
| 4   | 到时重复响 / 重复记记录      | 中     | 数据错误     | 上升沿判定 + DONE 态拒收（3.1）                                                                                |
| 5   | 长时段计时误差超 0.2%        | 低     | N-01 不达标  | 只用 tick 绝对差，不累加；实测 ±77 ms / 1500 s                                                                 |
| 6   | 功能薄、答辩没故事           | 中     | 分数不高     | 以三个技术点（时间可信、数据不丢、UI 不卡）为主线                                                              |
